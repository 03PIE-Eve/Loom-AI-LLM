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
using RecurringState = HistoryRecurringWorkflowState;
using Port = ports::ScheduledWorkflowPort;
using CalendarPort = ports::ScheduledWorkflowCalendarPort;

template<class T, class Service, class Call>
pr::Result<T> access(const pr::ServiceRef<Service>& ref, Call&& call)
{
    std::optional<pr::Result<T>> result;
    const auto accessed = ref.withService([&](Service& port) { result.emplace(call(port)); });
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

bool sameCalendar(const ports::RecurringWorkflowDefinition& a, const ports::RecurringWorkflowDefinition& b)
{
    const auto& x = a.rule;
    const auto& y = b.rule;
    return a.id == b.id && a.scope == b.scope && a.conversationId == b.conversationId &&
           x.kind == y.kind && x.timeZone == y.timeZone && x.hour == y.hour &&
           x.minute == y.minute && x.weekdays == y.weekdays && x.expression == y.expression;
}

bool terminal(State state)
{
    return state == State::Cancelled || state == State::Expired || state == State::Missed || state == State::RouteChanged;
}

bool recurringTerminal(RecurringState state)
{
    return state != RecurringState::Arming && state != RecurringState::Armed;
}

using TemplateState = HistoryTemplateScheduleState;
using TemplateEntries = QHash<QString, TemplateScheduleEntry>;

bool templateArmed(TemplateState state)
{
    return state == TemplateState::Arming || state == TemplateState::Armed;
}

bool templateGrantMayBeLive(TemplateState state)
{
    return templateArmed(state) || state == TemplateState::Exhausted;
}

bool templateIsRecurring(const TemplateScheduleDefinition& definition)
{
    return std::holds_alternative<ports::RecurringWorkflowDefinition>(definition);
}

template<class Entry, class Service>
std::optional<TemplateEntries> listTemplateEntries(const pr::ServiceRef<Service>& service, const QString& scope)
{
    const auto result = access<QVector<Entry>>(service, [&](Service& port) { return port.list(scope); });
    if (!result.hasValue()) return {};
    TemplateEntries entries;
    for (const auto& entry : result.value()) {
        if (entry.definition.scope == scope) entries.insert(entry.definition.id, entry);
    }
    return entries;
}

bool sameTemplateTiming(const TemplateScheduleDefinition& definition, const TemplateScheduleEntry& entry)
{
    if (const auto* once = std::get_if<ports::ScheduledWorkflowDefinition>(&definition)) {
        const auto* actual = std::get_if<ports::ScheduledWorkflowEntry>(&entry);
        return actual && sameTiming(*once, actual->definition);
    }
    const auto* actual = std::get_if<ports::RecurringWorkflowEntry>(&entry);
    return actual && sameCalendar(std::get<ports::RecurringWorkflowDefinition>(definition), actual->definition);
}

QString templateScheduleKey(const QString& scope, const QString& id)
{
    return scope + QLatin1Char('/') + id;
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

void ScheduledWorkflowConnection::attach(pr::ServiceRef<CalendarPort> service, pr::CancellationToken lifetime)
{
    ++calendarBinding_;
    calendar_ = std::move(service);
    calendarLifetime_ = lifetime;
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
    if (!serviceAvailable(true) && templateOnceScope_.isEmpty() && templateCalendarScope_.isEmpty()) timer_.stop();
    review_.reset();
    abandonStaged(false);
    render();
}

void ScheduledWorkflowConnection::detachCalendar()
{
    ++calendarBinding_;
    calendar_.reset();
    if (!serviceAvailable() && templateOnceScope_.isEmpty() && templateCalendarScope_.isEmpty()) timer_.stop();
    calendarEntries_.clear();
    recurringReview_.reset();
    abandonStaged(true);
    render();
}

void ScheduledWorkflowConnection::stop()
{
    timer_.stop();
    detach();
    detachCalendar();
}

void ScheduledWorkflowConnection::setScope(QString scope, QString recurringScope)
{
    scope_ = std::move(scope);
    recurringScope_ = std::move(recurringScope);
    if (serviceAvailable() || serviceAvailable(true)) timer_.start();
    render();
}

void ScheduledWorkflowConnection::setTemplateScopes(QString once, QString recurring)
{
    if (once == templateOnceScope_ && recurring == templateCalendarScope_) return;
    ++templateRouteRevision_;
    templateOnceScope_ = std::move(once);
    templateCalendarScope_ = std::move(recurring);
    if (!owner_.stopping_ && (!templateOnceScope_.isEmpty() || !templateCalendarScope_.isEmpty())) timer_.start();
}

void ScheduledWorkflowConnection::setTemplateCallbacks(TemplateCallbacks callbacks)
{
    templateCallbacks_ = std::move(callbacks);
}

QString ScheduledWorkflowConnection::templateScope(bool recurring) const
{
    return recurring ? templateCalendarScope_ : templateOnceScope_;
}

bool ScheduledWorkflowConnection::templateTimingAvailable(bool recurring) const
{
    return owner_.open_ && !owner_.stopping_ && !templateScope(recurring).isEmpty() &&
           (recurring ? calendar_ && !calendarLifetime_.isCancellationRequested() : service_ && !lifetime_.isCancellationRequested());
}

bool ScheduledWorkflowConnection::templateProviderAvailable(const QString& templateId) const
{
    const auto current = route();
    return owner_.open_ && !owner_.stopping_ && current.provider == "vllm" && !current.model.trimmed().isEmpty() &&
           isLocalModelEndpoint(QUrl(current.endpoint)) && templateCallbacks_.available && templateCallbacks_.dispatch &&
           templateCallbacks_.available(templateId);
}

bool ScheduledWorkflowConnection::templateAvailable(const QString& templateId, bool recurring) const
{
    return templateTimingAvailable(recurring) && templateProviderAvailable(templateId);
}

void ScheduledWorkflowConnection::saveTemplate(HistoryTemplateScheduleGrant grant)
{
    const bool recurring = templateIsRecurring(grant.definition);
    const auto scope = std::visit([](const auto& definition) { return definition.scope; }, grant.definition);
    const auto conversation = std::visit([](const auto& definition) { return definition.conversationId; }, grant.definition);
    if (!templateAvailable(grant.templateId, recurring) || scope != templateScope(recurring) ||
        !sameRoute(grant.route, route()) || conversation.isEmpty() || conversation != owner_.selected_ ||
        grant.workspaceId != owner_.selectedWorkspaceId_ || !owner_.historyReady_ || owner_.filter_.archived) return;
    post([this, grant = std::move(grant)](HistoryLane::Storage& db) {
        const bool saved = db->saveTemplateSchedule(grant, QDateTime::currentMSecsSinceEpoch()).has_value();
        return [this, saved] {
            if (owner_.stopping_) return;
            if (!saved) owner_.showError(tr("预约许可已经失效，请重新确认。"));
            poll();
        };
    });
}

void ScheduledWorkflowConnection::cancelTemplate(const QString& conversation, const QString& workspace, const QString& id)
{
    if (!owner_.open_ || owner_.stopping_ || !owner_.historyReady_ || owner_.filter_.archived || id.isEmpty() ||
        conversation != owner_.selected_ || workspace != owner_.selectedWorkspaceId_ || cancellingTemplates_.contains(id)) return;
    cancellingTemplates_.insert(id);
    ++operations_;
    owner_.lane_.post([this, conversation, workspace, id](HistoryLane::Storage& db) {
        const auto revoked = db->revokeTemplateSchedule(conversation, workspace, id);
        return [this, id, revoked] {
            --operations_;
            cancellingTemplates_.remove(id);
            if (revoked) notifyTemplateRevocation(*revoked);
            if (!owner_.stopping_) poll();
        };
    }, [this, id](const QString& error) {
        --operations_;
        cancellingTemplates_.remove(id);
        if (!owner_.stopping_) owner_.showError(error);
    });
}

void ScheduledWorkflowConnection::invalidateTemplateRoute()
{
    ++templateRouteRevision_;
    if (!owner_.open_ || owner_.stopping_) return;
    post([this](HistoryLane::Storage& db) {
        const auto revoked = db->invalidateTemplateScheduleRoutes();
        return [this, revoked] { notifyTemplateRevocation(revoked); poll(); };
    });
}

void ScheduledWorkflowConnection::bind(View& view)
{
    if (view_) disconnect(view_, nullptr, this, nullptr);
    review_.reset();
    recurringReview_.reset();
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

bool ScheduledWorkflowConnection::serviceAvailable(bool recurring) const
{
    if (owner_.stopping_ || !owner_.open_) return false;
    return recurring ? calendar_ && !calendarLifetime_.isCancellationRequested() && !recurringScope_.isEmpty()
                     : service_ && !lifetime_.isCancellationRequested() && !scope_.isEmpty();
}

bool ScheduledWorkflowConnection::available(bool recurring) const
{
    const auto current = route();
    return serviceAvailable(recurring) && current.provider == "vllm" && !current.model.trimmed().isEmpty() &&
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
    return claimingConversations_.contains(conversation) || std::any_of(staged_.cbegin(), staged_.cend(), [&](const Staged& row) {
        return row.launch.admission.conversationId == conversation;
    });
}

bool ScheduledWorkflowConnection::conversationBusy(const QString& conversation) const
{
    return owner_.runs_.contains(conversation) || owner_.admitting_.contains(conversation) ||
           owner_.goalAgent_.busyFor(conversation) || owner_.planReviews_.busyFor(conversation) ||
           owner_.userQuestions_.busyFor(conversation) || owner_.userQuestions_.waitingFor(conversation) ||
           owner_.workflows_.busyFor(conversation) || busyFor(conversation);
}

void ScheduledWorkflowConnection::render()
{
    if (!view_) return;
    const bool manage = owner_.open_ && !owner_.stopping_ && !scope_.isEmpty() && !owner_.selected_.isEmpty();
    view_->setScheduledWorkflowAccess(manage, manage && available(), manage && available(true));
    const bool manageTemplates = owner_.workflowScheduleViewCurrent(owner_.selected_, owner_.selectedWorkspaceId_);
    const auto templates = owner_.workflows_.templates();
    const auto id = templates.isEmpty() ? QString{} : templates.front().id;
    view_->setWorkflowScheduleAccess(manageTemplates, manageTemplates && templateAvailable(id),
                                    manageTemplates && templateAvailable(id, true));
}

void ScheduledWorkflowConnection::post(HistoryLane::Work work, const QString& claimingConversation)
{
    ++operations_;
    if (!claimingConversation.isEmpty()) {
        claimingConversations_.insert(claimingConversation);
        owner_.render();
    }
    owner_.lane_.post([this, work = std::move(work), claimingConversation](HistoryLane::Storage& store) {
        auto deliver = work(store);
        return [this, deliver = std::move(deliver), claimingConversation] {
            --operations_;
            claimingConversations_.remove(claimingConversation);
            if (deliver) deliver();
            if (!claimingConversation.isEmpty() && !owner_.stopping_) owner_.render();
        };
    }, [this, claimingConversation](const QString& error) {
        --operations_;
        claimingConversations_.remove(claimingConversation);
        if (!owner_.stopping_) {
            if (!claimingConversation.isEmpty()) owner_.render();
            owner_.showError(error);
        }
    });
}

void ScheduledWorkflowConnection::poll()
{
    const bool legacyAvailable = serviceAvailable() || serviceAvailable(true);
    const bool templatesConfigured = owner_.open_ && !owner_.stopping_ &&
        (!templateOnceScope_.isEmpty() || !templateCalendarScope_.isEmpty());
    if ((!legacyAvailable && !templatesConfigured) || busy()) return;
    render();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& id : staged_.keys()) {
        if (staged_.value(id).expiresAtUtcMs <= now) abandon(staged_.take(id).launch.admission);
    }
    const auto onceBinding = binding_;
    const auto calendarBinding = calendarBinding_;
    const auto current = route();
    const auto routeRevision = templateRouteRevision_;
    post([this, onceBinding, calendarBinding, legacyAvailable, templatesConfigured, current, routeRevision](HistoryLane::Storage& db) {
        auto rows = legacyAvailable ? db->scheduledWorkflows() : QVector<HistoryScheduledWorkflow>{};
        auto recurring = legacyAvailable ? db->recurringWorkflows() : QVector<HistoryRecurringWorkflow>{};
        auto templates = templatesConfigured ? db->templateSchedules() : QVector<HistoryTemplateSchedule>{};
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (std::any_of(rows.cbegin(), rows.cend(), [now](const auto& row) {
                return !terminal(row.state) && row.state != State::Admitted && row.expiresAtUtcMs <= now;
            })) {
            db->expireScheduledWorkflows(now);
            rows = db->scheduledWorkflows();
        }
        if (std::any_of(recurring.cbegin(), recurring.cend(), [now](const auto& row) {
                return !recurringTerminal(row.state) && row.expiresAtUtcMs <= now;
            })) {
            db->expireRecurringWorkflows(now);
            recurring = db->recurringWorkflows();
        }
        QVector<ports::WorkflowRunIdentity> revoked;
        const bool expired = std::any_of(templates.cbegin(), templates.cend(), [now](const auto& row) {
            return templateGrantMayBeLive(row.state) && row.expiresAtUtcMs <= now;
        });
        const bool routeChanged = std::any_of(templates.cbegin(), templates.cend(), [&current](const auto& row) {
            return templateGrantMayBeLive(row.state) && !sameRoute(row.route, current);
        });
        if (expired) revoked = db->expireTemplateSchedules(now);
        if (routeChanged) revoked += db->invalidateTemplateScheduleRoutes(current);
        if (expired || routeChanged) templates = db->templateSchedules();
        auto pending = templates.isEmpty() ? QVector<PendingTemplateScheduleDispatch>{} : db->pendingTemplateScheduleDispatches();
        return [this, rows = std::move(rows), recurring = std::move(recurring), templates = std::move(templates),
                pending = std::move(pending), revoked = std::move(revoked), onceBinding, calendarBinding, legacyAvailable,
                templatesConfigured, routeRevision] {
            notifyTemplateRevocation(revoked);
            if (onceBinding == binding_ && serviceAvailable() && !rows.isEmpty()) reconcile(rows);
            if (calendarBinding == calendarBinding_ && serviceAvailable(true) && !recurring.isEmpty()) reconcileCalendar(recurring);
            if (!owner_.stopping_ && templatesConfigured && routeRevision == templateRouteRevision_) {
                if (!templates.isEmpty()) reconcileTemplates(templates, pending);
                if (templateCallbacks_.changed) templateCallbacks_.changed(templates);
            }
            if (legacyAvailable && !owner_.stopping_ && !owner_.selected_.isEmpty()) present(owner_.selected_, rows, recurring);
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
}

void ScheduledWorkflowConnection::applyDue(const HistoryScheduledWorkflow& row, const ports::ScheduledWorkflowEntry& entry)
{
    const auto current = route();
    const bool ready = available() && !conversationBusy(row.definition.conversationId);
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
                owner_.publishRunDiagnostic(launch->admission);
                if (binding != binding_ || !serviceAvailable()) { abandon(launch->admission); return; }
                staged_.insert(row.definition.id, {*launch, row.expiresAtUtcMs});
            }
            if (binding == binding_ && serviceAvailable()) acknowledge(row.definition.id, row.definition);
        }};
    }, ready ? row.definition.conversationId : QString{});
}

void ScheduledWorkflowConnection::reconcileCalendar(const QVector<HistoryRecurringWorkflow>& rows)
{
    const auto listed = access<QVector<ports::RecurringWorkflowEntry>>(*calendar_, [&](CalendarPort& port) {
        return port.list(recurringScope_);
    });
    if (!listed.hasValue() || !serviceAvailable(true)) return;
    calendarEntries_.clear();
    for (const auto& entry : listed.value()) {
        if (entry.definition.scope == recurringScope_) calendarEntries_.insert(entry.definition.id, entry);
    }
    for (const auto& row : rows) {
        const auto& definition = row.definition;
        const auto entry = calendarEntries_.constFind(definition.id);
        if (entry == calendarEntries_.cend()) {
            if (recurringTerminal(row.state)) continue;
            const auto created = access<void>(*calendar_, [&](CalendarPort& port) { return port.create(definition); });
            const bool invalid = !created.hasValue() && created.error().code == pr::ErrorCode::InvalidArgument;
            if (created.hasValue() || invalid) {
                post([definition, invalid](HistoryLane::Storage& db) {
                    if (invalid) db->markRecurringWorkflowInvalidRule(definition);
                    else db->markRecurringWorkflowArmed(definition);
                    return HistoryLane::Delivered{};
                });
            }
            continue;
        }
        if (entry->cancelled || !sameCalendar(definition, entry->definition)) continue;
        const auto pending = staged_.constFind(definition.id);
        if (pending != staged_.cend() && pending->recurring &&
            pending->occurrenceAtUtcMs == entry->lastAcknowledgedAtUtcMs) {
            dispatchAcknowledged(definition.id);
            continue;
        }
        if (entry->pendingAtUtcMs && (!recurringTerminal(row.state) || row.state == RecurringState::Exhausted)) {
            applyRecurringDue(row, *entry);
        } else if (recurringTerminal(row.state)) {
            access<void>(*calendar_, [&](CalendarPort& port) { return port.cancel(recurringScope_, definition.id); });
        } else if (row.state == RecurringState::Arming) {
            post([definition](HistoryLane::Storage& db) {
                db->markRecurringWorkflowArmed(definition);
                return HistoryLane::Delivered{};
            });
        }
    }
}

void ScheduledWorkflowConnection::applyRecurringDue(const HistoryRecurringWorkflow& row, const ports::RecurringWorkflowEntry& entry)
{
    using Decision = RecurringResolution::Decision;
    const auto current = route();
    const bool ready = available(true) && !conversationBusy(row.definition.conversationId);
    const auto binding = calendarBinding_;
    post([this, row, entry, current, ready, binding](HistoryLane::Storage& db) {
        const auto resolved = db->resolveRecurringWorkflow(entry, current, ready, QDateTime::currentMSecsSinceEpoch());
        if (resolved.decision == Decision::Wait) return HistoryLane::Delivered{};
        return HistoryLane::Delivered{[this, row, entry, binding, resolved] {
            const bool connected = binding == calendarBinding_ && serviceAvailable(true);
            if (resolved.launch && !resolved.launch->admission.replayed) {
                owner_.publishRunDiagnostic(resolved.launch->admission);
                if (!connected) { abandon(resolved.launch->admission); return; }
                staged_.insert(row.definition.id, {*resolved.launch, row.expiresAtUtcMs, true, entry.pendingAtUtcMs});
            }
            if (connected) acknowledgeRecurring(row.definition.id, entry.pendingAtUtcMs);
        }};
    }, ready ? row.definition.conversationId : QString{});
}

void ScheduledWorkflowConnection::reconcileTemplates(const QVector<HistoryTemplateSchedule>& rows,
                                                      const QVector<PendingTemplateScheduleDispatch>& pending)
{
    const bool anyOnce = std::any_of(rows.cbegin(), rows.cend(), [](const auto& row) {
        return !templateIsRecurring(row.definition);
    });
    const bool anyRecurring = std::any_of(rows.cbegin(), rows.cend(), [](const auto& row) {
        return templateIsRecurring(row.definition);
    });
    const auto onceEntries = anyOnce && templateTimingAvailable(false) ?
        listTemplateEntries<ports::ScheduledWorkflowEntry>(*service_, templateOnceScope_) : std::nullopt;
    const auto calendarEntries = anyRecurring && templateTimingAvailable(true) ?
        listTemplateEntries<ports::RecurringWorkflowEntry>(*calendar_, templateCalendarScope_) : std::nullopt;

    QHash<QString, PendingTemplateScheduleDispatch> pendingBySchedule;
    for (const auto& dispatch : pending) {
        const auto& key = dispatch.occurrence;
        const auto lookup = templateScheduleKey(key.scope, key.scheduleId);
        if (!pendingBySchedule.contains(lookup)) pendingBySchedule.insert(lookup, dispatch);
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& row : rows) {
        const auto id = std::visit([](const auto& definition) { return definition.id; }, row.definition);
        const auto scope = std::visit([](const auto& definition) { return definition.scope; }, row.definition);
        const bool recurring = templateIsRecurring(row.definition);
        if (cancellingTemplates_.contains(id) || scope != templateScope(recurring)) continue;

        const auto queued = pendingBySchedule.constFind(templateScheduleKey(scope, id));
        const bool waitingDispatch = queued != pendingBySchedule.cend();
        if (waitingDispatch && queued->acknowledged) {
            dispatchTemplate(row, queued->occurrence);
            continue;
        }
        const auto& entries = recurring ? calendarEntries : onceEntries;
        if (!entries) continue;
        const auto timing = entries->constFind(id);
        if (timing == entries->cend()) {
            if (!waitingDispatch && templateArmed(row.state)) registerTemplate(row, now);
            continue;
        }
        if (!sameTemplateTiming(row.definition, *timing)) continue;
        const auto due = std::visit([](const auto& entry) { return entry.pendingAtUtcMs; }, *timing);
        const auto acknowledged = std::visit([](const auto& entry) { return entry.lastAcknowledgedAtUtcMs; }, *timing);
        const bool cancelled = std::visit([](const auto& entry) { return entry.cancelled; }, *timing);
        if (waitingDispatch) {
            const auto expected = queued->occurrence.dueAtUtcMs;
            // Cancelling future calendar timing retains its exact previous ACK.
            if (acknowledged == expected || (!cancelled && due == expected))
                acknowledgeTemplate(row, queued->occurrence, binding(recurring), acknowledged == expected, true);
            continue;
        }
        if (cancelled) {
            if (templateArmed(row.state)) {
                post([definition = row.definition](HistoryLane::Storage& db) {
                    db->markTemplateScheduleUnavailable(definition, TemplateState::Missed);
                    return HistoryLane::Delivered{};
                });
            }
        } else if (due && templateGrantMayBeLive(row.state)) {
            resolveTemplate(row, *timing);
        } else if (!templateArmed(row.state) && (recurring || !acknowledged)) {
            cancelTemplateTiming(row.definition);
        } else if (row.state == TemplateState::Arming) {
            post([definition = row.definition](HistoryLane::Storage& db) {
                db->markTemplateScheduleArmed(definition);
                return HistoryLane::Delivered{};
            });
        }
    }
}

void ScheduledWorkflowConnection::registerTemplate(const HistoryTemplateSchedule& row, qint64 nowUtcMs)
{
    const bool recurring = templateIsRecurring(row.definition);
    if (!templateTimingAvailable(recurring)) return;
    bool created = false;
    std::optional<TemplateState> unavailable;
    if (recurring) {
        const auto& definition = std::get<ports::RecurringWorkflowDefinition>(row.definition);
        const auto result = access<void>(*calendar_, [&](CalendarPort& port) { return port.create(definition); });
        created = result.hasValue();
        if (!created && result.error().code == pr::ErrorCode::InvalidArgument) unavailable = TemplateState::InvalidRule;
    } else {
        const auto& definition = std::get<ports::ScheduledWorkflowDefinition>(row.definition);
        if (nowUtcMs >= definition.dueAtUtcMs) unavailable = TemplateState::Missed;
        else created = access<void>(*service_, [&](Port& port) { return port.create(definition); }).hasValue();
    }
    if (!created && !unavailable) return;
    post([definition = row.definition, unavailable](HistoryLane::Storage& db) {
        if (unavailable) db->markTemplateScheduleUnavailable(definition, *unavailable);
        else db->markTemplateScheduleArmed(definition);
        return HistoryLane::Delivered{};
    });
}

void ScheduledWorkflowConnection::resolveTemplate(const HistoryTemplateSchedule& row, const TemplateScheduleEntry& entry)
{
    using Decision = TemplateScheduleResolution::Decision;
    const auto conversation = std::visit([](const auto& definition) { return definition.conversationId; }, row.definition);
    const bool recurring = templateIsRecurring(row.definition);
    const auto current = route();
    const bool ready = templateArmed(row.state) && templateAvailable(row.templateId, recurring) && !conversationBusy(conversation);
    const auto generation = binding(recurring);
    const auto routeRevision = templateRouteRevision_;
    post([this, row, entry, current, ready, generation, routeRevision](HistoryLane::Storage& db) {
        const auto resolved = db->resolveTemplateSchedule(entry, current, ready, QDateTime::currentMSecsSinceEpoch());
        if (resolved.decision == Decision::Wait) return HistoryLane::Delivered{};
        return HistoryLane::Delivered{[this, row, resolved, generation, routeRevision] {
            if (routeRevision != templateRouteRevision_) return;
            acknowledgeTemplate(row, resolved.occurrence, generation, false, resolved.decision != Decision::AckSkipped);
        }};
    }, ready ? conversation : QString{});
}

void ScheduledWorkflowConnection::acknowledgeTemplate(const HistoryTemplateSchedule& row, const TemplateScheduleOccurrence& key,
                                                       quint64 generation, bool alreadyAcknowledged, bool mayDispatch)
{
    const bool recurring = templateIsRecurring(row.definition);
    if (generation != binding(recurring) || !templateTimingAvailable(recurring) || key.scope != templateScope(recurring) ||
        key.dueAtUtcMs <= 0 || cancellingTemplates_.contains(key.scheduleId)) return;
    const bool acknowledged = alreadyAcknowledged || (recurring ?
        access<void>(*calendar_, [&](CalendarPort& port) { return port.acknowledge(key.scope, key.scheduleId, key.dueAtUtcMs); }).hasValue() :
        access<void>(*service_, [&](Port& port) { return port.acknowledge(key.scope, key.scheduleId, key.dueAtUtcMs); }).hasValue());
    if (acknowledged && mayDispatch) dispatchTemplate(row, key, true);
}

void ScheduledWorkflowConnection::dispatchTemplate(const HistoryTemplateSchedule& row, const TemplateScheduleOccurrence& key,
                                                    bool confirmAcknowledgement)
{
    const auto conversation = std::visit([](const auto& definition) { return definition.conversationId; }, row.definition);
    const auto current = route();
    const auto routeRevision = templateRouteRevision_;
    const bool ready = row.expiresAtUtcMs > QDateTime::currentMSecsSinceEpoch() && sameRoute(row.route, current) &&
        templateProviderAvailable(row.templateId) && !conversationBusy(conversation) && !cancellingTemplates_.contains(key.scheduleId);
    if (!ready && !confirmAcknowledgement) return;
    post([this, key, current, ready, row, conversation, confirmAcknowledgement, routeRevision](HistoryLane::Storage& db) {
        if (confirmAcknowledgement && !db->confirmTemplateScheduleAck(key)) return HistoryLane::Delivered{};
        if (!ready) return HistoryLane::Delivered{};
        const auto workflow = db->claimTemplateScheduleDispatch(key, current, QDateTime::currentMSecsSinceEpoch());
        if (!workflow) return HistoryLane::Delivered{};
        return HistoryLane::Delivered{[this, key, row, conversation, current, routeRevision, workflow] {
            const auto& owner = workflow->request.identity.owner;
            if (routeRevision == templateRouteRevision_ && !cancellingTemplates_.contains(key.scheduleId) &&
                owner.conversationId == conversation && owner.conversationId == workflow->admission.conversationId &&
                owner.workspaceId == row.workspaceId && owner.runId == workflow->admission.runId &&
                workflow->request.identity.templateId == row.templateId &&
                row.expiresAtUtcMs > QDateTime::currentMSecsSinceEpoch() && sameRoute(current, route()) &&
                templateProviderAvailable(row.templateId) && !conversationBusy(owner.conversationId) &&
                templateCallbacks_.dispatch(*workflow)) return;
            interruptTemplate(*workflow);
        }};
    }, ready ? conversation : QString{});
}

void ScheduledWorkflowConnection::interruptTemplate(const HistoryWorkflow& workflow)
{
    auto snapshot = workflow.snapshot;
    snapshot.status = ports::WorkflowStatus::Interrupted;
    post([this, snapshot = std::move(snapshot), admission = workflow.admission](HistoryLane::Storage& db) {
        const bool committed = db->saveWorkflowSnapshot(snapshot);
        return [this, admission, committed] {
            if (committed && !owner_.stopping_ && owner_.selected_ == admission.conversationId) owner_.load(admission.conversationId);
        };
    });
}

void ScheduledWorkflowConnection::notifyTemplateRevocation(const QVector<ports::WorkflowRunIdentity>& revoked)
{
    if (templateCallbacks_.revoke) {
        for (const auto& identity : revoked) templateCallbacks_.revoke(identity);
    }
}

void ScheduledWorkflowConnection::cancelTemplateTiming(const TemplateScheduleDefinition& definition)
{
    const bool recurring = templateIsRecurring(definition);
    if (!templateTimingAvailable(recurring)) return;
    if (const auto* once = std::get_if<ports::ScheduledWorkflowDefinition>(&definition)) {
        access<void>(*service_, [&](Port& port) { return port.cancel(once->scope, once->id); });
    } else {
        const auto& calendar = std::get<ports::RecurringWorkflowDefinition>(definition);
        access<void>(*calendar_, [&](CalendarPort& port) { return port.cancel(calendar.scope, calendar.id); });
    }
}

void ScheduledWorkflowConnection::acknowledge(const QString& id, const ports::ScheduledWorkflowDefinition& definition)
{
    if (!serviceAvailable() || (staged_.contains(id) && !available())) return;
    const auto acknowledged = access<void>(*service_, [&](Port& port) {
        return port.acknowledge(scope_, id, definition.dueAtUtcMs);
    });
    if (acknowledged.hasValue()) dispatchAcknowledged(id);
}

void ScheduledWorkflowConnection::acknowledgeRecurring(const QString& id, qint64 occurrenceAtUtcMs)
{
    if (!serviceAvailable(true)) return;
    const auto pending = staged_.constFind(id);
    const bool canDispatch = pending != staged_.cend() && pending->recurring && pending->occurrenceAtUtcMs == occurrenceAtUtcMs;
    if (canDispatch && !available(true)) return;
    const auto acknowledged = access<void>(*calendar_, [&](CalendarPort& port) {
        return port.acknowledge(recurringScope_, id, occurrenceAtUtcMs);
    });
    if (acknowledged.hasValue() && canDispatch) dispatchAcknowledged(id);
}

void ScheduledWorkflowConnection::dispatchAcknowledged(const QString& id)
{
    const auto pending = staged_.constFind(id);
    if (pending == staged_.cend() || !available(pending->recurring)) return;
    const auto staged = *pending;
    const auto current = route();
    const auto generation = binding(staged.recurring);
    post([this, id, staged, current, generation](HistoryLane::Storage& db) {
        const auto admission = staged.launch.admission;
        const bool allowed = db->canDispatchScheduledWorkflow(admission, current, QDateTime::currentMSecsSinceEpoch());
        return [this, id, staged, current, generation, allowed] {
            const auto pending = staged_.find(id);
            if (pending == staged_.end() || pending->launch.admission.runId != staged.launch.admission.runId) return;
            staged_.erase(pending);
            if (allowed && generation == binding(staged.recurring) && available(staged.recurring) && sameRoute(current, route()) &&
                staged.expiresAtUtcMs > QDateTime::currentMSecsSinceEpoch() &&
                owner_.startScheduledWorkflow(staged.launch, staged.expiresAtUtcMs, staged.recurring)) return;
            abandon(staged.launch.admission);
        };
    });
}

void ScheduledWorkflowConnection::abandonStaged(bool recurring)
{
    for (const auto& id : staged_.keys()) {
        if (staged_.value(id).recurring == recurring) abandon(staged_.take(id).launch.admission);
    }
}

void ScheduledWorkflowConnection::abandon(const HistoryAdmission& admission)
{
    post([this, admission](HistoryLane::Storage& db) {
        const bool committed = db->finish(admission.runId, admission.attemptId, HistoryOutcome::Cancelled, tr("预约摘要已停止"));
        return [this, admission, committed] {
            if (committed) owner_.publishRunDiagnostic(admission, HistoryOutcome::Cancelled);
        };
    });
}

void ScheduledWorkflowConnection::show(const QString& conversation)
{
    if (!view_ || !owner_.open_ || owner_.stopping_ || conversation != owner_.selected_) return;
    const auto view = view_;
    post([this, view, conversation](HistoryLane::Storage& db) {
        const auto records = db->scheduledWorkflows(conversation);
        const auto recurring = db->recurringWorkflows(conversation);
        return [this, view, conversation, records, recurring] {
            if (!view || view != view_ || conversation != owner_.selected_ || owner_.stopping_) return;
            present(conversation, records, recurring);
        };
    });
}

void ScheduledWorkflowConnection::present(const QString& conversation, const QVector<HistoryScheduledWorkflow>& records,
                                          const QVector<HistoryRecurringWorkflow>& recurring)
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
    for (const auto& record : recurring) {
        if (record.definition.conversationId != conversation) continue;
        const auto entry = calendarEntries_.constFind(record.definition.id);
        const bool exact = entry != calendarEntries_.cend() && !entry->cancelled && sameCalendar(record.definition, entry->definition);
        qint64 when = 0;
        if (!recurringTerminal(record.state) && exact) when = entry->pendingAtUtcMs ? entry->pendingAtUtcMs : entry->nextAtUtcMs;
        QString status;
        switch (record.state) {
        case RecurringState::Arming: status = tr("正在登记"); break;
        case RecurringState::Armed:
            status = exact && entry->pendingAtUtcMs ? tr("等待执行") : tr("已预约");
            break;
        case RecurringState::Cancelled: status = tr("已取消"); break;
        case RecurringState::Expired: status = tr("授权已过期"); break;
        case RecurringState::RouteChanged: status = tr("模型配置已变更"); break;
        case RecurringState::Exhausted: status = tr("次数已用完"); break;
        case RecurringState::InvalidRule: status = tr("规则无效"); break;
        }
        const bool cancellable = !recurringTerminal(record.state) || staged_.contains(record.definition.id) ||
                                 owner_.hasScheduledWorkflowRun(conversation, record.runId);
        rows.append({record.definition.id, record.materialName, record.route.model, status, when, cancellable,
                     record.definition.rule, record.approvedRuns, record.admittedRuns});
    }
    view_->showScheduledWorkflows(conversation, rows);
}

void ScheduledWorkflowConnection::review(const QString& conversation, const ui::ScheduledWorkflowDraft& draft)
{
    if (!view_ || conversation != owner_.selected_) return;
    review_.reset();
    recurringReview_.reset();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const bool recurring = draft.rule.has_value();
    const bool validTime = recurring ? draft.expiresAtUtcMs > now && draft.maxRuns > 0
                                    : draft.dueAtUtcMs > now && draft.expiresAtUtcMs > draft.dueAtUtcMs;
    if (!available(recurring) || !owner_.historyReady_ || !validTime || draft.prompt.trimmed().isEmpty()) {
        view_->showScheduledWorkflowError(conversation, draft.requestId, tr("请核对执行时间、有效期和摘要指令。"));
        return;
    }
    try {
        const auto current = route();
        const auto material = owner_.scheduledWorkflowSnapshot(draft.path, current.endpoint);
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto prompt = draft.prompt.trimmed();
        if (recurring) {
            recurringReview_ = HistoryRecurringWorkflowGrant{{id, recurringScope_, conversation, *draft.rule}, tr("周期资料摘要"),
                prompt, current, material.name, material.content, draft.expiresAtUtcMs, draft.maxRuns};
        } else {
            review_ = HistoryScheduledWorkflowGrant{{id, scope_, conversation, draft.dueAtUtcMs}, tr("定时资料摘要"),
                prompt, current, material.name, material.content, draft.expiresAtUtcMs};
        }
        view_->showScheduledWorkflowReview(conversation, {id, material.name, prompt,
            current.model, current.endpoint,
            QString::fromLatin1(QCryptographicHash::hash(material.content, QCryptographicHash::Sha256).toHex()),
            QString::fromUtf8(material.content).left(400), draft.dueAtUtcMs, draft.expiresAtUtcMs, draft.requestId,
            draft.rule, draft.maxRuns});
    } catch (const std::exception& error) {
        view_->showScheduledWorkflowError(conversation, draft.requestId, QString::fromUtf8(error.what()));
    }
}

void ScheduledWorkflowConnection::confirm(const QString& conversation, const QString& id)
{
    if (conversation != owner_.selected_) return;
    if (recurringReview_ && recurringReview_->definition.id == id && recurringReview_->definition.conversationId == conversation &&
        available(true) && sameRoute(recurringReview_->route, route())) {
        auto grant = std::exchange(recurringReview_, {});
        post([this, grant = std::move(*grant), conversation](HistoryLane::Storage& db) {
            db->saveRecurringWorkflow(grant, QDateTime::currentMSecsSinceEpoch());
            return [this, conversation] { show(conversation); poll(); };
        });
        return;
    }
    if (!review_ || review_->definition.id != id || review_->definition.conversationId != conversation ||
        !available() || !sameRoute(review_->route, route())) return;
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
        const bool recurring = it == before.cend();
        std::optional<QString> run;
        if (recurring) run = db->cancelRecurringWorkflow(conversation, id);
        else if (db->cancelScheduledWorkflow(conversation, id)) run = it->runId;
        return [this, conversation, id, run, recurring] {
            if (!run) return;
            if (staged_.contains(id)) abandon(staged_.take(id).launch.admission);
            if (!run->isEmpty()) owner_.cancelScheduledWorkflowRun(conversation, *run);
            if (recurring && serviceAvailable(true)) {
                access<void>(*calendar_, [&](CalendarPort& port) { return port.cancel(recurringScope_, id); });
            } else if (!recurring && serviceAvailable()) {
                access<void>(*service_, [&](Port& port) { return port.cancel(scope_, id); });
            }
            show(conversation);
            poll();
        };
    });
}

} // namespace loom_ai
