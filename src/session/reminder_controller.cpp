#include "reminder_controller.hpp"
#include <plugin_runtime/ui/notifications.hpp>
#include <algorithm>
#include <stdexcept>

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
    rules_.clear();
    calendar_ = std::move(ref);
    calendarLifetime_ = token;
    refresh();
}
void ReminderController::detachCalendar()
{
    ++calendarEpoch_;
    calendar_.reset();
    rules_.clear();
    recover("calendar-list");
    display();
}

void ReminderController::invalidate()
{
    ++bindingEpoch_;
    for (const auto& source : deliveries_) source.requestCancel();
    deliveries_.clear();
    cancelling_.clear();
    entries_.clear();
    rules_.clear();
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
        const bool changed = !rules_.isEmpty();
        rules_.clear();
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
            if (source && sameDefinition(*source, definition))
                labels.insert(definition.id, row.calendar ? ui::calendarLabel(*row.calendar) : ui::CalendarLabel{});
        }
    }
    if (rules_ == labels) return false;
    rules_ = std::move(labels);
    return true;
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
    dialog_->display(valid && available(), calendarAvailable(), schedules, rules_, messages);
}
void ReminderController::openDialog()
{
    if (!page_ || stopping_ || !ready_ || conversation_.isEmpty() || scope_.isEmpty()) return;
    if (dialog_) { dialog_->raise(); dialog_->activateWindow(); return; }
    dialog_ = new ui::ReminderDialog(page_);
    connect(dialog_, &ui::ReminderDialog::createRequested, this,
        [this](QString id, QString title, QString prompt, qint64 at, qint64 interval) {
            create(std::move(id), std::move(title), std::move(prompt), at, interval);
        });
    connect(dialog_, &ui::ReminderDialog::calendarRequested, this,
        [this](QString id, QString title, QString prompt, ReminderCalendarRule rule) {
            create(std::move(id), std::move(title), std::move(prompt), 0, 0, std::move(rule));
        });
    connect(dialog_, &ui::ReminderDialog::cancelRequested, this, &ReminderController::cancel);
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
    disconnect(dialog_, nullptr, this, nullptr);
    dialog_->reject();
    dialog_.clear();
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
void ReminderController::stop()
{
    stopping_ = true;
    closeDialog();
    detachCalendar();
    detach();
    notify_ = {};
    ++inboxRevision_;
}
}
