#include "scheduled_workflow_connection.hpp"
#include "session_controller.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <exception>
#include <utility>

namespace loom_ai {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;

namespace {
using State = HistoryScheduledWorkflowState;
using Port = ports::ScheduledWorkflowPort;

template<class T, class Call>
pr::Result<T> access(const pr::ServiceRef<Port>& ref, Call&& call)
{
    std::optional<pr::Result<T>> result;
    const auto accessed = ref.withService([&](Port& port) { result.emplace(call(port)); });
    if (!accessed.hasValue()) return pr::Result<T>::failure(accessed.error());
    if (!result) return pr::Result<T>::failure(pr::makeError(pr::ErrorCode::DependencyMissing, "Scheduled delivery unavailable"));
    return std::move(*result);
}

bool sameTiming(const ports::ScheduledWorkflowDefinition& a, const ports::ScheduledWorkflowDefinition& b)
{
    return a.id == b.id && a.scope == b.scope && a.conversationId == b.conversationId && a.dueAtUtcMs == b.dueAtUtcMs;
}

bool sameRoute(const HistoryScheduledRoute& a, const HistoryScheduledRoute& b)
{
    return a.provider == b.provider && a.model == b.model && a.endpoint == b.endpoint;
}

bool terminal(State state)
{
    return state == State::Cancelled || state == State::Expired || state == State::Missed || state == State::RouteChanged;
}
}

ScheduledWorkflowConnection::ScheduledWorkflowConnection(SessionController& owner) : owner_(owner)
{
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &ScheduledWorkflowConnection::poll);
}

void ScheduledWorkflowConnection::attach(pr::ServiceRef<Port> service, pr::CancellationToken lifetime)
{
    ++binding_;
    service_ = std::move(service);
    lifetime_ = lifetime;
    if (!owner_.stopping_) timer_.start();
    render();
}

void ScheduledWorkflowConnection::attach(pr::ServiceRef<ports::HarnessPort> tools, pr::CancellationToken lifetime)
{
    tools_ = std::move(tools);
    toolsLifetime_ = lifetime;
    render();
}

void ScheduledWorkflowConnection::detachTools()
{
    tools_.reset();
    render();
}

void ScheduledWorkflowConnection::detach()
{
    ++binding_;
    service_.reset();
    timer_.stop();
    review_.reset();
    const auto pending = std::exchange(staged_, {});
    for (const auto& item : pending) abandon(item.launch.admission);
    render();
}

void ScheduledWorkflowConnection::stop()
{
    detach();
}

void ScheduledWorkflowConnection::setScope(QString scope)
{
    scope_ = std::move(scope);
    if (serviceAvailable()) timer_.start();
    render();
}

void ScheduledWorkflowConnection::bind(View& view)
{
    if (view_) disconnect(view_, nullptr, this, nullptr);
    review_.reset();
    view_ = &view;
    connect(&view, &View::scheduledWorkflowsRequested, this, &ScheduledWorkflowConnection::show);
    connect(&view, &View::scheduledWorkflowReviewRequested, this, &ScheduledWorkflowConnection::review);
    connect(&view, &View::scheduledWorkflowConfirmRequested, this, &ScheduledWorkflowConnection::confirm);
    connect(&view, &View::scheduledWorkflowCancelRequested, this, &ScheduledWorkflowConnection::cancel);
    render();
}

HistoryScheduledRoute ScheduledWorkflowConnection::route() const
{
    return {owner_.settings_.provider, owner_.settings_.model, owner_.settings_.endpoint};
}

bool ScheduledWorkflowConnection::serviceAvailable() const
{
    return service_ && !lifetime_.isCancellationRequested() && !owner_.stopping_ && owner_.open_ && !scope_.isEmpty();
}

bool ScheduledWorkflowConnection::available() const
{
    const auto current = route();
    return serviceAvailable() && current.provider == "vllm" && !current.model.trimmed().isEmpty() &&
           isLocalModelEndpoint(QUrl(current.endpoint)) && owner_.agent_ && !owner_.agentLifetime_.isCancellationRequested() &&
           owner_.presets_->offers("material-workflow") && materialAvailable();
}

bool ScheduledWorkflowConnection::materialAvailable() const
{
    if (!tools_ || toolsLifetime_.isCancellationRequested()) return false;
    bool ready = false;
    const auto access = tools_->withService([&](ports::HarnessPort& harness) {
        const auto tools = harness.tools();
        ready = std::any_of(tools.cbegin(), tools.cend(), [](const auto& tool) {
            return tool.name == "read_material" && !tool.generation.isEmpty();
        });
    });
    return access.hasValue() && ready;
}

bool ScheduledWorkflowConnection::busyFor(const QString& conversation) const
{
    return std::any_of(staged_.cbegin(), staged_.cend(), [&](const Staged& row) {
        return row.launch.admission.conversationId == conversation;
    });
}

void ScheduledWorkflowConnection::render()
{
    if (!view_) return;
    const bool manage = owner_.open_ && !owner_.stopping_ && !scope_.isEmpty() && !owner_.selected_.isEmpty();
    view_->setScheduledWorkflowAccess(manage, manage && available());
}

void ScheduledWorkflowConnection::post(HistoryLane::Work work)
{
    ++operations_;
    owner_.lane_.post([this, work = std::move(work)](HistoryLane::Storage& store) {
        auto deliver = work(store);
        return [this, deliver = std::move(deliver)] {
            --operations_;
            if (deliver) deliver();
        };
    }, [this](const QString& error) {
        --operations_;
        if (!owner_.stopping_) owner_.showError(error);
    });
}

void ScheduledWorkflowConnection::poll()
{
    if (!serviceAvailable() || busy()) return;
    render();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& id : staged_.keys()) {
        if (staged_.value(id).expiresAtUtcMs <= now) abandon(staged_.take(id).launch.admission);
    }
    const auto binding = binding_;
    post([this, binding](HistoryLane::Storage& db) {
        auto rows = db->scheduledWorkflows();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (std::any_of(rows.cbegin(), rows.cend(), [now](const auto& row) {
                return !terminal(row.state) && row.state != State::Admitted && row.expiresAtUtcMs <= now;
            })) {
            db->expireScheduledWorkflows(now);
            rows = db->scheduledWorkflows();
        }
        return [this, rows, binding] {
            if (binding == binding_ && serviceAvailable() && !rows.isEmpty()) reconcile(rows);
        };
    });
}

void ScheduledWorkflowConnection::reconcile(const QVector<HistoryScheduledWorkflow>& rows)
{
    const auto listed = access<QVector<ports::ScheduledWorkflowEntry>>(*service_, [&](Port& port) { return port.list(scope_); });
    if (!listed.hasValue() || !serviceAvailable()) return;
    QHash<QString, ports::ScheduledWorkflowEntry> entries;
    for (const auto& entry : listed.value()) {
        if (entry.definition.scope == scope_) entries.insert(entry.definition.id, entry);
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& row : rows) {
        const auto& definition = row.definition;
        const auto it = entries.constFind(definition.id);
        const auto exact = it != entries.cend() && sameTiming(definition, it->definition);
        if (exact && row.state == State::Cancelled && !it->cancelled) {
            access<void>(*service_, [&](Port& port) { return port.cancel(scope_, definition.id); });
        } else if (exact && it->pendingAtUtcMs == definition.dueAtUtcMs) {
            if (terminal(row.state) || row.state == State::Admitted) acknowledge(definition.id, definition);
            else applyDue(row, *it);
        } else if (row.state == State::Admitted && exact && !it->cancelled &&
                   it->lastAcknowledgedAtUtcMs == definition.dueAtUtcMs) {
            dispatchAcknowledged(definition.id);
        } else if (terminal(row.state) && exact && !it->cancelled && !it->lastAcknowledgedAtUtcMs) {
            access<void>(*service_, [&](Port& port) { return port.cancel(scope_, definition.id); });
        } else if (!terminal(row.state) && row.state != State::Admitted &&
                   now >= definition.dueAtUtcMs &&
                   (it == entries.cend() || (exact && (it->cancelled || it->lastAcknowledgedAtUtcMs)))) {
            post([definition, now](HistoryLane::Storage& db) {
                db->markScheduledWorkflowMissed(definition, now);
                return HistoryLane::Delivered{};
            });
        } else if ((row.state == State::Arming && exact && !it->cancelled) ||
                   ((row.state == State::Arming || row.state == State::Armed) &&
                    it == entries.cend() && now < definition.dueAtUtcMs &&
                    access<void>(*service_, [&](Port& port) { return port.create(definition); }).hasValue())) {
            post([definition](HistoryLane::Storage& db) {
                db->markScheduledWorkflowArmed(definition);
                return HistoryLane::Delivered{};
            });
        }
    }
    if (!owner_.selected_.isEmpty()) present(owner_.selected_, rows);
}

void ScheduledWorkflowConnection::applyDue(const HistoryScheduledWorkflow& row, const ports::ScheduledWorkflowEntry& entry)
{
    const auto conversation = row.definition.conversationId;
    const auto current = route();
    const bool busyConversation = owner_.runs_.contains(conversation) || owner_.admitting_.contains(conversation) ||
                                  owner_.goalAgent_.busyFor(conversation) || busyFor(conversation);
    const bool ready = available() && !busyConversation;
    const auto binding = binding_;
    post([this, row, entry, current, ready, binding](HistoryLane::Storage& db) {
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (!db->markScheduledWorkflowDue(entry, now)) return HistoryLane::Delivered{};
        if (!sameRoute(current, row.route)) {
            db->markScheduledWorkflowRouteChanged(row.definition, current);
            return HistoryLane::Delivered{};
        }
        if (!ready) return HistoryLane::Delivered{};
        const auto launch = db->admitScheduledWorkflow(entry, current, now);
        return HistoryLane::Delivered{[this, binding, row, launch] {
            if (!launch) return;
            if (!launch->admission.replayed) {
                if (binding != binding_ || !serviceAvailable()) { abandon(launch->admission); return; }
                staged_.insert(row.definition.id, {*launch, row.expiresAtUtcMs});
            }
            if (binding == binding_ && serviceAvailable()) acknowledge(row.definition.id, row.definition);
        }};
    });
}

void ScheduledWorkflowConnection::acknowledge(const QString& id, const ports::ScheduledWorkflowDefinition& definition)
{
    if (!serviceAvailable() || (staged_.contains(id) && !available())) return;
    const auto acknowledged = access<void>(*service_, [&](Port& port) {
        return port.acknowledge(scope_, id, definition.dueAtUtcMs);
    });
    if (acknowledged.hasValue()) dispatchAcknowledged(id);
}

void ScheduledWorkflowConnection::dispatchAcknowledged(const QString& id)
{
    if (!staged_.contains(id) || !available()) return;
    const auto staged = staged_.value(id);
    const auto current = route();
    const auto binding = binding_;
    post([this, id, staged, current, binding](HistoryLane::Storage& db) {
        const auto admission = staged.launch.admission;
        const bool allowed = db->canDispatchScheduledWorkflow(admission, current, QDateTime::currentMSecsSinceEpoch());
        return [this, id, staged, current, binding, allowed] {
            if (!staged_.remove(id)) return;
            if (allowed && binding == binding_ && available() && sameRoute(current, route()) &&
                staged.expiresAtUtcMs > QDateTime::currentMSecsSinceEpoch() &&
                owner_.startScheduledWorkflow(staged.launch, staged.expiresAtUtcMs)) return;
            abandon(staged.launch.admission);
        };
    });
}

void ScheduledWorkflowConnection::abandon(const HistoryAdmission& admission)
{
    post([admission](HistoryLane::Storage& db) {
        db->finish(admission.runId, admission.attemptId, HistoryOutcome::Cancelled, tr("预约摘要已停止"));
        return HistoryLane::Delivered{};
    });
}

void ScheduledWorkflowConnection::show(const QString& conversation)
{
    if (!view_ || !owner_.open_ || owner_.stopping_ || conversation != owner_.selected_) return;
    const auto view = view_;
    post([this, view, conversation](HistoryLane::Storage& db) {
        const auto records = db->scheduledWorkflows(conversation);
        return [this, view, conversation, records] {
            if (!view || view != view_ || conversation != owner_.selected_ || owner_.stopping_) return;
            present(conversation, records);
        };
    });
}

void ScheduledWorkflowConnection::present(const QString& conversation, const QVector<HistoryScheduledWorkflow>& records)
{
    if (!view_) return;
    QVector<ui::ScheduledWorkflowRow> rows;
    for (const auto& record : records) {
        if (record.definition.conversationId != conversation) continue;
        QString status;
        switch (record.state) {
        case State::Arming: status = tr("正在登记"); break;
        case State::Armed: status = tr("已预约"); break;
        case State::Due: status = tr("等待执行"); break;
        case State::Admitted: status = tr("已创建运行"); break;
        case State::Cancelled: status = tr("已取消"); break;
        case State::Missed: status = tr("错过执行时间"); break;
        case State::Expired: status = tr("授权已过期"); break;
        case State::RouteChanged: status = tr("模型配置已变更"); break;
        }
        const bool cancellable = !terminal(record.state) && (record.state != State::Admitted ||
            staged_.contains(record.definition.id) || owner_.hasScheduledWorkflowRun(conversation, record.runId));
        rows.append({record.definition.id, record.materialName, record.route.model, status,
                     record.definition.dueAtUtcMs, cancellable});
    }
    view_->showScheduledWorkflows(conversation, rows);
}

void ScheduledWorkflowConnection::review(const QString& conversation, const ui::ScheduledWorkflowDraft& draft)
{
    if (!view_ || conversation != owner_.selected_) return;
    review_.reset();
    if (!available() || !owner_.historyReady_ || draft.dueAtUtcMs <= QDateTime::currentMSecsSinceEpoch() ||
        draft.expiresAtUtcMs <= draft.dueAtUtcMs || draft.prompt.trimmed().isEmpty()) {
        view_->showScheduledWorkflowError(conversation, draft.requestId, tr("请核对执行时间、有效期和摘要指令。"));
        return;
    }
    try {
        const auto current = route();
        const auto material = owner_.scheduledWorkflowSnapshot(draft.path, current.endpoint);
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        review_ = HistoryScheduledWorkflowGrant{{id, scope_, conversation, draft.dueAtUtcMs}, tr("定时资料摘要"),
                     draft.prompt.trimmed(), current, material.name, material.content, draft.expiresAtUtcMs};
        view_->showScheduledWorkflowReview(conversation, {id, material.name, review_->prompt,
            current.model, current.endpoint,
            QString::fromLatin1(QCryptographicHash::hash(material.content, QCryptographicHash::Sha256).toHex()),
            QString::fromUtf8(material.content).left(400), draft.dueAtUtcMs, draft.expiresAtUtcMs, draft.requestId});
    } catch (const std::exception& error) {
        view_->showScheduledWorkflowError(conversation, draft.requestId, QString::fromUtf8(error.what()));
    }
}

void ScheduledWorkflowConnection::confirm(const QString& conversation, const QString& id)
{
    if (!review_ || review_->definition.id != id || review_->definition.conversationId != conversation ||
        conversation != owner_.selected_ || !available() || !sameRoute(review_->route, route())) return;
    auto grant = std::exchange(review_, {});
    post([this, grant = std::move(*grant), conversation](HistoryLane::Storage& db) {
        db->saveScheduledWorkflow(grant, QDateTime::currentMSecsSinceEpoch());
        return [this, conversation] { show(conversation); poll(); };
    });
}

void ScheduledWorkflowConnection::cancel(const QString& conversation, const QString& id)
{
    if (!owner_.open_ || owner_.stopping_ || owner_.selected_ != conversation) return;
    post([this, conversation, id](HistoryLane::Storage& db) {
        const auto before = db->scheduledWorkflows(conversation);
        const auto it = std::find_if(before.cbegin(), before.cend(), [&](const auto& row) { return row.definition.id == id; });
        const auto run = it != before.cend() ? it->runId : QString{};
        const bool cancelled = db->cancelScheduledWorkflow(conversation, id);
        return [this, conversation, id, run, cancelled] {
            if (!cancelled) return;
            if (staged_.contains(id)) abandon(staged_.take(id).launch.admission);
            owner_.cancelScheduledWorkflowRun(conversation, run);
            if (serviceAvailable()) access<void>(*service_, [&](Port& port) { return port.cancel(scope_, id); });
            show(conversation);
            poll();
        };
    });
}

} // namespace loom_ai
