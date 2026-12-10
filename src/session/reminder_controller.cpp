#include "reminder_controller.hpp"
#include <plugin_runtime/ui/notifications.hpp>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace loom_ai {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;
using namespace ports;
namespace {
template<class Port, class Attach, class Detach>
pr::Result<void> bindOptional(const pr::Context& root, const char* key, Attach attach, Detach detach)
{
    pr::Runtime child([key, attach, detach](pr::Context ctx) {
        auto route = ctx.consume<Port>({key});
        if (!route.hasValue()) return pr::failedTask(route.error());
        auto effect = ctx.effect([ctx, route = route.value(), attach, detach](pr::EffectSetupContext setup) {
            auto cleanup = setup.addCleanup([detach] { detach(); return pr::completedTask(); });
            if (!cleanup.hasValue()) return pr::failedTask(cleanup.error());
            attach(ctx, route, setup.cancellation());
            return pr::completedTask();
        }, key);
        return effect.hasValue() ? effect.value().ready() : pr::failedTask(effect.error());
    }, {pr::ServiceRequirement::of<Port>({key})});
    auto mounted = root.inject(child);
    return mounted.hasValue() ? pr::Result<void>::success() : pr::Result<void>::failure(mounted.error());
}

template<class T, class Port, class F>
pr::Result<T> access(pr::ServiceRef<Port> ref, F operation)
{
    std::optional<pr::Result<T>> value;
    const auto entered = ref.withService([&](Port& port) { value.emplace(operation(port)); });
    return entered.hasValue() ? std::move(*value) : pr::Result<T>::failure(entered.error());
}
bool sameDefinition(const ReminderDefinition& a, const ReminderDefinition& b)
{
    return a.scope == b.scope && a.id == b.id && a.conversationId == b.conversationId && a.title == b.title &&
        a.prompt == b.prompt && a.firstAtUtcMs == b.firstAtUtcMs && a.intervalMs == b.intervalMs;
}
bool sameSchedule(const ReminderEntry& left, const ReminderEntry& right)
{
    return sameDefinition(left.definition, right.definition) && left.nextAtUtcMs == right.nextAtUtcMs && left.pendingAtUtcMs == right.pendingAtUtcMs &&
        left.lastAcknowledgedAtUtcMs == right.lastAcknowledgedAtUtcMs && left.cancelled == right.cancelled;
}
bool isActive(const ReminderEntry& entry)
{
    return !entry.cancelled && (entry.nextAtUtcMs || entry.pendingAtUtcMs);
}

bool sameRule(const std::optional<ReminderCalendarRule>& a, const std::optional<ReminderCalendarRule>& b)
{
    if (!a || !b) return a.has_value() == b.has_value();
    return a->kind == b->kind && a->timeZone == b->timeZone && a->hour == b->hour && a->minute == b->minute &&
           a->weekdays == b->weekdays && a->expression == b->expression;
}

QString formatTiming(const ReminderTiming& timing)
{
    if (timing.calendar) {
        const auto label = ui::calendarLabel(*timing.calendar);
        return QObject::tr("%1（%2）").arg(label.summary, label.zone);
    }
    const auto date = QDateTime::fromMSecsSinceEpoch(timing.firstAtUtcMs, Qt::UTC);
    const auto first = QObject::tr("%1（本地 %2）").arg(date.toString(Qt::ISODateWithMs), date.toLocalTime().toString("yyyy-MM-dd HH:mm:ss.zzz"));
    if (!timing.intervalMs) return first;
    return timing.intervalMs % 1000 ? QObject::tr("%1 起，每隔 %2 毫秒").arg(first).arg(timing.intervalMs)
                                   : QObject::tr("%1 起，每隔 %2 秒").arg(first).arg(timing.intervalMs / 1000);
}

ReminderTiming timingOf(const ReminderCalendarEntry& row)
{
    return {row.calendar ? 0 : row.entry.definition.firstAtUtcMs, row.entry.definition.intervalMs, row.calendar};
}
}

ReminderController::ReminderController(HistoryLane& lane) : lane_(lane)
{
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &ReminderController::poll);
}
pr::Result<void> ReminderController::mount(pr::Context root)
{
    const QPointer<ReminderController> self(this);
    auto reminders = bindOptional<ReminderPort>(root, reminderKey,
        [self](pr::Context, auto ref, auto token) { if (self) self->attach(ref, token); },
        [self] { if (self) self->detach(); });
    if (!reminders.hasValue()) return reminders;
    auto calendar = bindOptional<ReminderCalendarPort>(root, reminderCalendarKey,
        [self](pr::Context, auto ref, auto token) { if (self) self->attachCalendar(ref, token); },
        [self] { if (self) self->detachCalendar(); });
    if (!calendar.hasValue()) return calendar;
    auto management = bindOptional<ReminderManagementPort>(root, reminderManagementKey,
        [self](pr::Context, auto ref, auto token) { if (self) self->attachManagement(ref, token); },
        [self] { if (self) self->detachManagement(); });
    if (!management.hasValue()) return management;
    auto proposal = bindOptional<ReminderProposalPort>(root, reminderProposalKey,
        [self](pr::Context, auto ref, auto token) { if (self) self->attachProposal(ref, token); },
        [self] { if (self) self->detachProposal(); });
    if (!proposal.hasValue()) return proposal;
    return bindOptional<pr::ui::NotificationService>(root, "ui.notifications",
        [self](pr::Context ctx, auto ref, auto token) {
            if (self) self->setNotifier([ctx, ref, token](const QString& title) {
                if (token.isCancellationRequested()) return;
                ref.withService([&](pr::ui::NotificationService& service) {
                    service.post(ctx, {pr::ui::NotificationLevel::Info, QObject::tr("会话提醒 · %1").arg(title).toUtf8().toStdString(), {}});
                });
            });
        }, [self] { if (self) self->setNotifier({}); });
}
bool ReminderController::available() const { return !stopping_ && ref_ && !lifetime_.isCancellationRequested(); }

bool ReminderController::calendarAvailable() const
{
    return available() && calendar_ && !calendarLifetime_.isCancellationRequested();
}
void ReminderController::attachCalendar(pr::ServiceRef<ReminderCalendarPort> ref, pr::CancellationToken token)
{
    ++calendarEpoch_;
    invalidateProposal();
    rules_.clear();
    calendar_ = std::move(ref);
    calendarLifetime_ = token;
    refresh();
}
void ReminderController::detachCalendar()
{
    ++calendarEpoch_;
    invalidateProposal();
    calendar_.reset();
    rules_.clear();
    editable_.clear();
    recover("calendar-list");
    display();
}

bool ReminderController::managementAvailable() const
{
    return calendarAvailable() && management_ && !managementLifetime_.isCancellationRequested();
}

void ReminderController::attachManagement(pr::ServiceRef<ReminderManagementPort> ref, pr::CancellationToken token)
{
    invalidateProposal();
    management_ = std::move(ref);
    managementLifetime_ = std::move(token);
    refresh();
}

void ReminderController::detachManagement()
{
    invalidateProposal();
    management_.reset();
    editable_.clear();
    display();
}

void ReminderController::attachProposal(pr::ServiceRef<ReminderProposalPort> ref, pr::CancellationToken token)
{
    invalidateProposal();
    proposal_ = std::move(ref);
    proposalLifetime_ = std::move(token);
    display();
}

void ReminderController::detachProposal()
{
    invalidateProposal();
    proposal_.reset();
    display();
}

void ReminderController::invalidate()
{
    ++bindingEpoch_;
    invalidateProposal();
    for (const auto& source : deliveries_) source.requestCancel();
    deliveries_.clear();
    cancelling_.clear();
    entries_.clear();
    rules_.clear();
    editable_.clear();
    errorKey_.clear();
    lastError_.clear();
}
void ReminderController::attach(pr::ServiceRef<ReminderPort> ref, pr::CancellationToken token)
{
    invalidate();
    ref_ = std::move(ref); lifetime_ = token;
    refresh();
}
void ReminderController::detach()
{
    invalidate();
    ref_.reset();
    refresh();
    if (dialog_) dialog_->status(tr("提醒服务不可用，可查看已收到的提醒"));
}
void ReminderController::setScope(QString scope)
{
    if (scope == scope_) return;
    invalidate();
    closeDialog();
    scope_ = std::move(scope);
    inbox_.clear();
    readInbox();
    refresh();
}
void ReminderController::select(QString conversation, bool ready)
{
    if (conversation_ == conversation && ready_ == ready) return;
    const bool changed = conversation_ != conversation;
    if (!ready) invalidateProposal();
    ready_ = ready;
    conversation_ = std::move(conversation);
    if (changed) {
        closeDialog();
        inbox_.clear();
        readInbox();
    }
    display();
}
void ReminderController::bind(View* view)
{
    if (page_) disconnect(page_, nullptr, this, nullptr);
    closeDialog();
    page_ = view;
    connect(view, &View::remindersRequested, this, &ReminderController::openDialog);
    display();
}
void ReminderController::refresh()
{
    scheduleTimer();
    poll();
    display();
}
void ReminderController::scheduleTimer()
{
    if (!available() || scope_.isEmpty()) timer_.stop();
    else if (!timer_.isActive()) timer_.start();
}
void ReminderController::error(QString key, const QString& text)
{
    errorKey_ = std::move(key);
    lastError_ = text;
    if (dialog_) dialog_->status(text);
}
void ReminderController::recover(const QString& key)
{
    if (errorKey_ != key) return;
    errorKey_.clear();
    lastError_.clear();
    if (dialog_) dialog_->status({});
}
void ReminderController::poll()
{
    if (!available() || scope_.isEmpty()) return;
    const auto epoch = bindingEpoch_;
    const auto result = access<QVector<ReminderEntry>>(*ref_, [scope = scope_](ReminderPort& port) { return port.list(scope); });
    if (epoch != bindingEpoch_ || !available()) return;
    if (!result.hasValue()) { error("list", QString::fromStdString(result.error().message)); return; }
    recover("list");
    const auto& listed = result.value();
    const bool labelsChanged = readRules(listed);
    if (epoch != bindingEpoch_ || !available()) return;
    if (labelsChanged || !std::equal(listed.cbegin(), listed.cend(), entries_.cbegin(), entries_.cend(), sameSchedule)) {
        entries_ = listed;
        display();
    }
    for (const auto& entry : listed) {
        if (entry.definition.scope == scope_ && !entry.cancelled && entry.pendingAtUtcMs > 0 &&
            !deliveries_.contains(entry.definition.id) && !cancelling_.contains(entry.definition.id)) deliver(entry);
    }
}

bool ReminderController::readRules(const QVector<ReminderEntry>& entries)
{
    if (!calendarAvailable()) {
        const bool changed = !rules_.isEmpty() || !editable_.isEmpty();
        rules_.clear();
        editable_.clear();
        return changed;
    }
    if (!dialog_) return false;
    const auto epoch = calendarEpoch_, base = bindingEpoch_;
    const auto dialog = dialog_;
    const auto result = access<QVector<ReminderCalendarEntry>>(*calendar_, [scope = scope_](auto& port) {
        return port.listCalendar(scope);
    });
    if (epoch != calendarEpoch_ || base != bindingEpoch_ || dialog_ != dialog) return false;
    QHash<QString, ui::CalendarLabel> labels;
    QHash<QString, ReminderCalendarEntry> editable;
    if (!result.hasValue()) {
        error("calendar-list", QString::fromStdString(result.error().message));
    } else {
        recover("calendar-list");
        QHash<QString, const ReminderDefinition*> visible;
        for (const auto& row : entries)
            if (row.definition.scope == scope_ && row.definition.conversationId == conversation_)
                visible.insert(row.definition.id, &row.definition);
        for (const auto& row : result.value()) {
            const auto& definition = row.entry.definition;
            const auto* source = visible.value(definition.id);
            if (source && sameDefinition(*source, definition)) {
                labels.insert(definition.id, row.calendar ? ui::calendarLabel(*row.calendar) : ui::CalendarLabel{});
                if (isActive(row.entry) && managementAvailable()) editable.insert(definition.id, row);
            }
        }
    }
    const bool changed = rules_ != labels || editable.size() != editable_.size() ||
        std::any_of(editable.constBegin(), editable.constEnd(), [&](const ReminderCalendarEntry& row) {
            const auto old = editable_.constFind(row.entry.definition.id);
            return old == editable_.cend() || !sameSchedule(old->entry, row.entry) || !sameRule(old->calendar, row.calendar);
        });
    rules_ = std::move(labels);
    editable_ = std::move(editable);
    return changed;
}

void ReminderController::deliver(const ReminderEntry& entry)
{
    const auto& definition = entry.definition;
    HistoryReminder message{definition.id, definition.conversationId, definition.title, definition.prompt, entry.pendingAtUtcMs};
    const auto epoch = bindingEpoch_;
    const auto scope = scope_;
    pr::CancellationSource source;
    const auto token = source.token();
    deliveries_.insert(message.id, source);
    ++jobs_;
    lane_.post([this, message, scope, epoch, token](HistoryLane::Storage& db) {
        if (!db) throw std::runtime_error("Reminder history unavailable");
        const bool inserted = !token.isCancellationRequested() && db->recordReminder(scope, message);
        return [this, message, scope, epoch, token, inserted] {
            --jobs_;
            if (epoch != bindingEpoch_) return;
            if (scope == scope_ && conversation_ == message.conversationId &&
                (inserted || std::none_of(inbox_.cbegin(), inbox_.cend(), [&](const auto& row) {
                    return row.id == message.id && row.dueAtUtcMs == message.dueAtUtcMs;
                }))) readInbox();
            if (!available() || scope != scope_) { deliveries_.remove(message.id); return; }
            const auto notify = notify_;
            if (inserted && notify) {
                // The bell is best effort. A failing host contribution cannot block the durable receipt.
                try { notify(message.title); } catch (...) {}
            }
            if (epoch != bindingEpoch_) return;
            deliveries_.remove(message.id);
            if (cancelling_.contains(message.id)) { finishCancel(message.id); return; }
            if (!available() || token.isCancellationRequested()) return;
            const auto ack = access<void>(*ref_, [&](ReminderPort& port) { return port.acknowledge(scope, message.id, message.dueAtUtcMs); });
            if (epoch != bindingEpoch_) return;
            if (!ack.hasValue()) error("delivery/" + message.id, QString::fromStdString(ack.error().message));
            else recover("delivery/" + message.id);
        };
    }, [this, id = message.id, epoch](const QString& reason) {
        --jobs_;
        if (epoch != bindingEpoch_) return;
        deliveries_.remove(id);
        if (cancelling_.contains(id)) finishCancel(id);
        else error("delivery/" + id, reason);
    });
}
void ReminderController::readInbox()
{
    const auto revision = ++inboxRevision_;
    if (stopping_ || scope_.isEmpty() || conversation_.isEmpty()) return;
    ++jobs_;
    lane_.post([this, revision, id = conversation_, scope = scope_](HistoryLane::Storage& db) {
        auto values = db && db->reminderScope() == scope ? db->reminderInbox(id) : QVector<HistoryReminder>{};
        return [this, revision, values = std::move(values)] {
            --jobs_;
            if (!stopping_ && revision == inboxRevision_) { inbox_ = values; recover("inbox"); display(); }
        };
    }, [this, revision](const QString& reason) { --jobs_; if (!stopping_ && revision == inboxRevision_) error("inbox", reason); });
}
void ReminderController::display()
{
    const bool valid = !stopping_ && !scope_.isEmpty() && !conversation_.isEmpty() && ready_;
    if (page_) page_->setRemindersVisible(valid && (available() || !inbox_.isEmpty()));
    if (!dialog_) return;
    QVector<ReminderEntry> schedules;
    for (const auto& row : entries_) if (row.definition.scope == scope_ && row.definition.conversationId == conversation_) schedules.append(row);
    QVector<ui::ReminderMessage> messages;
    for (const auto& row : inbox_) messages.append({row.id, row.title, row.prompt, row.dueAtUtcMs});
    dialog_->display(valid && available(), calendarAvailable(), schedules, rules_, messages,
                     valid && managementAvailable() ? editable_ : QHash<QString, ReminderCalendarEntry>{});
    dialog_->setProposalDestination(modelRoute_.model, modelRoute_.endpoint.toString());
    dialog_->setProposalAvailable(valid && proposalAvailable());
    dialog_->setProposalPending(proposalJob_ && proposalCurrent(*proposalJob_));
}
void ReminderController::openDialog()
{
    if (!page_ || stopping_ || !ready_ || conversation_.isEmpty() || scope_.isEmpty()) return;
    if (dialog_) { dialog_->raise(); dialog_->activateWindow(); return; }
    dialog_ = new ui::ReminderDialog(page_);
    const auto owner = dialog_;
    connect(dialog_, &QDialog::finished, this, [this, owner] {
        if (dialog_ != owner) return;
        invalidateProposal();
        dialog_.clear();
    });
    connect(dialog_, &ui::ReminderDialog::createRequested, this,
        [this](QString id, QString title, QString prompt, qint64 at, qint64 interval) {
            create(std::move(id), std::move(title), std::move(prompt), at, interval);
        });
    connect(dialog_, &ui::ReminderDialog::calendarRequested, this,
        [this](QString id, QString title, QString prompt, ReminderCalendarRule rule) {
            create(std::move(id), std::move(title), std::move(prompt), 0, 0, std::move(rule));
        });
    connect(dialog_, &ui::ReminderDialog::cancelRequested, this, &ReminderController::cancel);
    connect(dialog_, &ui::ReminderDialog::editRequested, this, &ReminderController::edit);
    connect(dialog_, &ui::ReminderDialog::proposalRequested, this, &ReminderController::beginProposal);
    connect(dialog_, &ui::ReminderDialog::draftRequested, this, [this](const QString& id, qint64 due) {
        for (const auto& message : inbox_) if (message.id == id && message.dueAtUtcMs == due && message.conversationId == conversation_) {
            if (page_ && ready_) page_->appendReminderDraft(conversation_, message.prompt);
            closeDialog();
            return;
        }
    });
    const auto opened = dialog_;
    refresh();
    if (!opened || opened != dialog_) return;
    if (!lastError_.isEmpty()) dialog_->status(lastError_);
    else if (!available()) dialog_->status(tr("提醒服务不可用，可查看已收到的提醒"));
    dialog_->open();
}
void ReminderController::closeDialog()
{
    if (!dialog_) return;
    invalidateProposal();
    disconnect(dialog_, nullptr, this, nullptr);
    dialog_->reject();
    dialog_.clear();
}
void ReminderController::edit(ReminderCalendarEntry expected, ReminderEdit change)
{
    if (!dialog_ || !ready_ || !managementAvailable()) return;
    const auto& definition = expected.entry.definition;
    if (definition.scope != scope_ || definition.conversationId != conversation_) return;
    if (deliveries_.contains(definition.id) || cancelling_.contains(definition.id)) {
        dialog_->editFailed(tr("该提醒正在确认投递。请在收件后重试。"));
        return;
    }
    const auto dialog = dialog_;
    const auto result = access<void>(*management_, [expected = std::move(expected), change = std::move(change)](auto& port) mutable {
        return port.update(expected, std::move(change));
    });
    if (!dialog || dialog_ != dialog) return;
    if (!result.hasValue()) dialog->editFailed(QString::fromStdString(result.error().message));
    else dialog->edited();
    poll();
}
void ReminderController::create(QString id, QString title, QString prompt, qint64 at, qint64 interval,
                                std::optional<ReminderCalendarRule> rule)
{
    if (!ready_ || !available() || scope_.isEmpty() || conversation_.isEmpty()) return;
    if (rule && !calendarAvailable()) return;
    const auto epoch = bindingEpoch_, calendarEpoch = calendarEpoch_;
    const auto dialog = dialog_;
    ReminderDefinition definition{scope_, std::move(id), conversation_, std::move(title), std::move(prompt), at, interval};
    const auto result = rule ? access<void>(*calendar_, [&](auto& port) { return port.createCalendar(definition, *rule); })
                             : access<void>(*ref_, [&](auto& port) { return port.create(definition); });
    if (epoch != bindingEpoch_ || (rule && calendarEpoch != calendarEpoch_) || !dialog || dialog_ != dialog) return;
    if (!result.hasValue()) { error("create", QString::fromStdString(result.error().message)); return; }
    recover("create");
    dialog_->created();
    poll();
}
void ReminderController::cancel(QString id)
{
    if (!ready_ || !available()) return;
    const auto found = std::find_if(entries_.cbegin(), entries_.cend(), [&](const auto& row) {
        return row.definition.scope == scope_ && row.definition.conversationId == conversation_ && row.definition.id == id;
    });
    if (found == entries_.cend() || found->cancelled || cancelling_.contains(id)) return;
    cancelling_.insert(id, conversation_);
    auto pending = deliveries_.constFind(id);
    if (pending != deliveries_.cend()) {
        pending.value().requestCancel();
        if (dialog_) dialog_->status(tr("正在取消提醒…"));
        return;
    }
    finishCancel(id);
}
void ReminderController::finishCancel(const QString& id)
{
    if (!available() || !cancelling_.contains(id)) return;
    const auto epoch = bindingEpoch_;
    const auto result = access<void>(*ref_, [scope = scope_, id](ReminderPort& port) { return port.cancel(scope, id); });
    if (epoch != bindingEpoch_) return;
    const auto origin = cancelling_.take(id);
    if (!result.hasValue()) { error("cancel/" + id, QString::fromStdString(result.error().message)); return; }
    recover("cancel/" + id);
    recover("delivery/" + id);
    if (dialog_ && origin == conversation_) dialog_->status(tr("提醒已取消"));
    poll();
}

void ReminderController::setModelRoute(ModelConfig route)
{
    if (modelRoute_.provider == route.provider && modelRoute_.model == route.model && modelRoute_.endpoint == route.endpoint) return;
    modelRoute_ = std::move(route);
    invalidateProposal();
    display();
}

bool ReminderController::proposalAvailable() const
{
    return managementAvailable() && proposal_ && !proposalLifetime_.isCancellationRequested() && model_ &&
           modelRoute_.provider == ModelProvider::Vllm && !modelRoute_.model.trimmed().isEmpty() &&
           isLocalModelEndpoint(modelRoute_.endpoint);
}

bool ReminderController::proposalCurrent(const ProposalJob& work) const
{
    return ready_ && proposalAvailable() && work.epoch == proposalEpoch_ && work.scope == scope_ &&
           work.conversation == conversation_ && work.dialog && work.dialog == dialog_ && work.dialog->isVisible();
}

void ReminderController::invalidateProposal()
{
    ++proposalEpoch_;
    if (proposalJob_) proposalJob_->stop.requestCancel();
}

void ReminderController::beginProposal(const QString& input, const QDateTime& exactTime)
{
    if (!dialog_ || !dialog_->isVisible() || !ready_ || !proposalAvailable() || proposalJob_ ||
        conversation_.isEmpty() || scope_.isEmpty()) return;
    std::optional<qint64> explicitAt;
    if (exactTime.isValid()) {
        explicitAt = exactTime.toMSecsSinceEpoch();
        if (*explicitAt <= QDateTime::currentMSecsSinceEpoch()) {
            dialog_->status(tr("请选择未来的触发时间。"));
            return;
        }
    }
    const auto work = std::make_shared<ProposalJob>();
    work->id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    work->scope = scope_;
    work->conversation = conversation_;
    work->dialog = dialog_;
    work->epoch = ++proposalEpoch_;
    const auto snapshot = access<QVector<ReminderCalendarEntry>>(*calendar_, [&](auto& port) { return port.listCalendar(work->scope); });
    if (!proposalCurrent(*work)) return;
    if (!snapshot.hasValue()) { dialog_->status(QString::fromStdString(snapshot.error().message)); return; }
    QJsonArray rows;
    for (const auto& row : snapshot.value()) {
        const auto& definition = row.entry.definition;
        if (definition.scope != work->scope || definition.conversationId != work->conversation || !isActive(row.entry)) continue;
        work->rows.append(row);
        const auto next = row.entry.pendingAtUtcMs ? row.entry.pendingAtUtcMs : row.entry.nextAtUtcMs;
        QJsonObject description{{"alias", QStringLiteral("R%1").arg(work->rows.size())}, {"title", definition.title},
            {"next_at", QDateTime::fromMSecsSinceEpoch(next, Qt::UTC).toString(Qt::ISODateWithMs)},
            {"interval_seconds", double(definition.intervalMs / 1000)}};
        if (row.calendar) {
            const auto label = ui::calendarLabel(*row.calendar);
            description.insert("rule", label.summary);
            description.insert("time_zone", label.zone);
        }
        rows.append(description);
    }
    if (!model_->admitReminderProposal(work->id, modelRoute_, input, explicitAt, rows, work->stop.token())) {
        dialog_->status(tr("无法准备提醒提案。请缩短指令或在提醒列表中直接操作。"));
        return;
    }
    proposalJob_ = work;
    dialog_->setProposalPending(true);
    dialog_->status(tr("正在生成提醒提案…"));
    const auto output = std::make_shared<ReminderProposal>();
    work->task.emplace(proposal_->invoke([id = work->id, stop = work->stop.token(), output](auto& port) {
        return port.propose(id, stop, output);
    }));
}

void ReminderController::pollProposal()
{
    if (!proposalJob_) return;
    if (!proposalCurrent(*proposalJob_)) proposalJob_->stop.requestCancel();
    if (!proposalJob_->task || !proposalJob_->task->isReady()) return;
    auto work = std::exchange(proposalJob_, {});
    const auto result = work->task->tryResult();
    const auto proposal = model_->reminderProposal(work->id);
    model_->release(work->id);
    if (!proposalCurrent(*work)) { display(); return; }
    work->dialog->setProposalPending(false);
    if (!result || !result->hasValue()) {
        work->dialog->status(result ? QString::fromStdString(result->error().message) : tr("提醒提案已结束"));
        return;
    }
    if (!proposal) { work->dialog->status(tr("无法核验本次提醒提案")); return; }
    offerProposal(std::move(work), *proposal);
}

void ReminderController::offerProposal(std::shared_ptr<ProposalJob> work, const ReminderProposal& proposal)
{
    if (proposal.kind == ReminderProposalKind::List) {
        poll();
        if (proposalCurrent(*work)) work->dialog->status(tr("此会话有 %1 条有效提醒，请查看提醒列表。").arg(editable_.size()));
        return;
    }
    if (proposal.kind == ReminderProposalKind::Clarify) { work->dialog->status(proposal.message); return; }

    std::optional<ReminderCalendarEntry> target;
    if (proposal.kind != ReminderProposalKind::Create) {
        bool valid = false;
        const int index = proposal.target.mid(1).toInt(&valid) - 1;
        if (!valid || index < 0 || index >= work->rows.size()) {
            work->dialog->status(tr("提案引用了本会话以外的提醒，请重新描述。"));
            return;
        }
        target = work->rows.at(index);
    }
    auto confirmed = proposal;
    QString heading, details;
    switch (proposal.kind) {
    case ReminderProposalKind::Create:
        if (!proposal.edit.timing) return;
        heading = tr("确认新建提醒");
        details = tr("%1\n\n%2\n\n%3").arg(proposal.edit.title, proposal.edit.prompt, formatTiming(*proposal.edit.timing));
        break;
    case ReminderProposalKind::Update: {
        heading = tr("确认修改提醒");
        const auto& old = target->entry.definition;
        const auto previousTiming = timingOf(*target);
        if (confirmed.edit.timing && confirmed.edit.timing->firstAtUtcMs == previousTiming.firstAtUtcMs &&
            confirmed.edit.timing->intervalMs == previousTiming.intervalMs &&
            sameRule(confirmed.edit.timing->calendar, previousTiming.calendar))
            confirmed.edit.timing.reset();
        if (confirmed.edit.title.isEmpty()) confirmed.edit.title = old.title;
        if (confirmed.edit.prompt.isEmpty()) confirmed.edit.prompt = old.prompt;
        details = tr("原提醒\n%1\n%2\n%3\n\n修改后\n%4\n%5\n%6")
            .arg(old.title, old.prompt, formatTiming(previousTiming), confirmed.edit.title, confirmed.edit.prompt,
                 formatTiming(confirmed.edit.timing.value_or(previousTiming)));
        break;
    }
    case ReminderProposalKind::Cancel:
        heading = tr("确认取消提醒");
        details = tr("%1\n\n%2\n\n%3").arg(target->entry.definition.title, target->entry.definition.prompt, formatTiming(timingOf(*target)));
        break;
    default:
        return;
    }
    if (!proposalCurrent(*work)) return;
    work->dialog->status({});
    work->dialog->reviewProposal(heading, details, [this, work, confirmed = std::move(confirmed), target](bool approved) {
        if (!proposalCurrent(*work)) return;
        if (approved) applyProposal(*work, confirmed, target);
        invalidateProposal();
    });
}

void ReminderController::applyProposal(const ProposalJob& work, const ReminderProposal& proposal,
                                       const std::optional<ReminderCalendarEntry>& target)
{
    if (!proposalCurrent(work)) return;
    if (target && (deliveries_.contains(target->entry.definition.id) || cancelling_.contains(target->entry.definition.id))) {
        work.dialog->status(tr("该提醒正在确认投递。请在收件后重新申请。"));
        return;
    }
    std::optional<pr::Result<void>> result;
    if (proposal.kind == ReminderProposalKind::Create && proposal.edit.timing) {
        const auto& timing = *proposal.edit.timing;
        ReminderDefinition definition{work.scope, work.id, work.conversation,
            proposal.edit.title, proposal.edit.prompt, timing.firstAtUtcMs, timing.intervalMs};
        result.emplace(timing.calendar ? access<void>(*calendar_, [&](auto& port) { return port.createCalendar(definition, *timing.calendar); })
                                       : access<void>(*ref_, [&](auto& port) { return port.create(definition); }));
    } else if (proposal.kind == ReminderProposalKind::Update && target) {
        result.emplace(access<void>(*management_, [&](auto& port) { return port.update(*target, proposal.edit); }));
    } else if (proposal.kind == ReminderProposalKind::Cancel && target) {
        result.emplace(access<void>(*management_, [&](auto& port) { return port.cancel(*target); }));
    }
    if (!proposalCurrent(work) || !result) return;
    work.dialog->status(result->hasValue() ? tr("提醒已更新") : QString::fromStdString(result->error().message));
    poll();
}

void ReminderController::stop()
{
    stopping_ = true;
    closeDialog();
    detachProposal();
    detachManagement();
    detachCalendar();
    detach();
    notify_ = {};
    ++inboxRevision_;
}
}
