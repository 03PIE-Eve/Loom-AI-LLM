#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QDateTimeEdit>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>
#include <future>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
using View = loom::ai::ui::WorkbenchView;
namespace pr = plugin_runtime;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class P> void wait(P ready, const char* message)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 7000) { QApplication::processEvents(); QThread::msleep(1); }
    check(ready(), message);
}
template<class T> T* widget(QWidget* root, const char* name)
{
    auto* result = root->findChild<T*>(name); check(result, name); return result;
}

class Stub final : public ReminderPort {
public:
    QVector<ReminderEntry> schedules;
    bool failAck = true, failList = false, pendingOnCreate = false;
    int acknowledgements = 0, cancels = 0;
    pr::Result<void> create(ReminderDefinition d) override
    {
        schedules.append({d, pendingOnCreate ? 0 : d.firstAtUtcMs, pendingOnCreate ? d.firstAtUtcMs : 0});
        return pr::Result<void>::success();
    }
    pr::Result<QVector<ReminderEntry>> list(const QString& scope) override
    {
        if (failList) return pr::Result<QVector<ReminderEntry>>::failure(pr::makeError(pr::ErrorCode::ConfigIo, "list-error"));
        QVector<ReminderEntry> result;
        for (const auto& entry : schedules) if (entry.definition.scope == scope) result.append(entry);
        return pr::Result<QVector<ReminderEntry>>::success(result);
    }
    pr::Result<void> cancel(const QString& scope, const QString& id) override
    {
        for (auto& entry : schedules) if (entry.definition.scope == scope && entry.definition.id == id) {
            ++cancels;
            entry.cancelled = true; entry.nextAtUtcMs = entry.pendingAtUtcMs = 0;
            return pr::Result<void>::success();
        }
        return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "unknown"));
    }
    pr::Result<void> acknowledge(const QString& scope, const QString& id, qint64 due) override
    {
        for (auto& entry : schedules) if (entry.definition.scope == scope && entry.definition.id == id && entry.pendingAtUtcMs == due) {
            ++acknowledgements;
            if (failAck) return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigIo, "ack-error"));
            entry.lastAcknowledgedAtUtcMs = due; entry.pendingAtUtcMs = 0;
            return pr::Result<void>::success();
        }
        return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "wrong occurrence"));
    }
};

void enter(QWidget* root, QString title, QString text, int minutes)
{
    widget<QLineEdit>(root,"loomAiReminderTitle")->setText(title);
    widget<QPlainTextEdit>(root,"loomAiReminderPrompt")->setPlainText(text);
    widget<QDateTimeEdit>(root,"loomAiReminderFirst")->setDateTime(QDateTime::currentDateTime().addSecs(600));
    widget<QSpinBox>(root,"loomAiReminderInterval")->setValue(minutes);
    widget<QPushButton>(root,"loomAiCreateReminder")->click();
}
void settle(SessionController& session)
{
    const auto closed = session.stop();
    wait([&] { return closed.isReady(); }, "shutdown stuck");
    check(closed.tryResult()->hasValue(), "shutdown failed");
}
void uiFlow(const pr::ServiceRef<ReminderPort>& ref, Stub& stub)
{
    QTemporaryDir folder;
    QString id, scope;
    {
        HistoryStore db(folder.path());
        id = db.createConversation("existing");
        scope = db.reminderScope();
    }
    std::atomic_int sends{0};
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest&, const Cancelled&, const TextDelta&) {
        ++sends; return ModelResult{ModelStatus::Completed, {}, "unexpected", {}};
    }, nullptr);
    {
        SessionController session(folder.path(), model);
        session.bindTo({});
        QStringList notices;
        session.reminders().setNotifier([&](const QString& title) {
            notices.append(title);
            throw std::runtime_error("simulated unavailable bell");
        });
        session.reminders().attach(ref, {});
        auto page = session.createPage();
        page->show();
        auto* launch = widget<QPushButton>(page.get(), "loomAiReminders");
        wait([&] { return launch->isVisible(); }, "existing conversation has no reminder control");
        launch->click();
        auto* dialog = widget<QDialog>(page.get(),"loomAiReminderDialog");
        enter(dialog, "One time", "review this draft", 0);
        enter(dialog, "Interval", "repeat later", 12);
        check(stub.schedules.size() == 2 && stub.schedules[0].definition.scope == scope &&
              stub.schedules[0].definition.conversationId == id && stub.schedules[0].definition.intervalMs == 0 &&
              stub.schedules[1].definition.intervalMs == 720000, "wrong scoped definitions");
        auto* planned = widget<QListWidget>(dialog, "loomAiReminderSchedules");
        planned->setCurrentRow(1);
        widget<QPushButton>(dialog,"loomAiCancelReminder")->click();
        check(stub.schedules[1].cancelled && stub.cancels == 1, "cancel not persisted");
        auto& due = stub.schedules[0];
        const auto occurrence = due.definition.firstAtUtcMs;
        due.pendingAtUtcMs = occurrence; due.nextAtUtcMs = 0;
        auto* inbox = widget<QListWidget>(dialog,"loomAiReminderInbox");
        auto* status = widget<QLabel>(dialog,"loomAiReminderStatus");
        wait([&] { return inbox->count() == 1 && stub.acknowledgements >= 1; }, "pending occurrence not delivered");
        check(!due.lastAcknowledgedAtUtcMs && notices == QStringList{"One time"}, "failed acknowledgement or duplicated bell");
        stub.failAck = false;
        wait([&] { return due.lastAcknowledgedAtUtcMs == occurrence; }, "durable duplicate not acknowledged");
        check(inbox->count() == 1 && notices.size() == 1 && !status->text().contains("ack-error"), "duplicate delivery or stale error");
        stub.failList = true;
        wait([&] { return status->text() == "list-error"; }, "list fault hidden");
        stub.failList = false;
        wait([&] { return status->text().isEmpty(); }, "recovered list still displays failure");
        auto* prompt = widget<QPlainTextEdit>(page.get(),"loomAiPrompt");
        prompt->setPlainText("existing draft");
        widget<QPushButton>(dialog,"loomAiUseReminder")->click();
        check(prompt->toPlainText() == "existing draft\nreview this draft" && sends == 0, "reminder replaced or sent draft");
        settle(session);
    }
    {
        SessionController offline(folder.path());
        offline.bindTo({});
        auto page = offline.createPage();
        page->show();
        auto* launch = widget<QPushButton>(page.get(),"loomAiReminders");
        wait([&] { return launch->isVisible(); }, "offline cold inbox unavailable");
        launch->click();
        auto* dialog = widget<QDialog>(page.get(),"loomAiReminderDialog");
        check(widget<QListWidget>(dialog,"loomAiReminderInbox")->count() == 1 &&
              widget<QPlainTextEdit>(dialog,"loomAiReminderBody")->toPlainText() == "review this draft" &&
              !widget<QPushButton>(dialog,"loomAiCreateReminder")->isEnabled(), "offline inbox or capability");
        settle(offline);
    }
    HistoryStore db(folder.path());
    check(db.reminderInbox(id).size() == 1 && db.turns(id).isEmpty(), "reminder produced a Run or duplicate delivery");
}

void ordering(const pr::ServiceRef<ReminderPort>& ref, Stub& stub)
{
    QTemporaryDir folder;
    HistoryLane lane;
    QString id, scope;
    lane.post([&](HistoryLane::Storage& db) {
        db = std::make_unique<HistoryStore>(folder.path());
        const auto key = db->reminderScope();
        const auto session = db->createConversation("ordering");
        return [&,key,session] { id=session; scope=key; };
    }, [](const QString&) { check(false, "history init failed"); });
    wait([&] { return !id.isEmpty(); }, "scoped history not initialized");
    stub.schedules.clear(); stub.failAck = false; stub.pendingOnCreate = true;
    const int priorCancels = stub.cancels;
    const int priorAcks = stub.acknowledgements;
    ReminderController coordinator(lane);
    View view;
    view.show();
    view.setSessions({{id,"ordering"}}, id);
    coordinator.bind(&view);
    coordinator.attach(ref, {});
    coordinator.setScope(scope);
    coordinator.select(id, true);
    widget<QPushButton>(&view,"loomAiReminders")->click();
    auto* dialog = widget<QDialog>(&view,"loomAiReminderDialog");

    // A history-lane barrier gives the UI an admitted but uncommitted delivery deterministically.
    std::promise<void> gate;
    const auto unblock = gate.get_future().share();
    lane.post([unblock](HistoryLane::Storage&) {
        unblock.wait_for(std::chrono::seconds(3)); return HistoryLane::Delivered{};
    }, [](const QString&) {});
    enter(dialog,"Cancel queued", "not committed", 1);
    widget<QListWidget>(dialog,"loomAiReminderSchedules")->setCurrentRow(0);
    widget<QPushButton>(dialog,"loomAiCancelReminder")->click();
    check(stub.cancels == priorCancels && widget<QLabel>(dialog,"loomAiReminderStatus")->text() == QStringLiteral("正在取消提醒…"),
          "acknowledged cancellation before prior history operation drained");
    gate.set_value();
    wait([&] { return stub.cancels == priorCancels + 1 && !coordinator.busy(); }, "deferred cancellation never completed");
    check(stub.acknowledgements == priorAcks && widget<QListWidget>(dialog,"loomAiReminderInbox")->count() == 0,
          "cancelled-before-write delivered or acknowledged");

    // Re-enter from the first-insert notification: this occurrence already committed before cancellation.
    coordinator.setNotifier([&](const QString& title) {
        if (title != "Cancel committed") return;
        auto* list = widget<QListWidget>(dialog, "loomAiReminderSchedules");
        for (int row = 0; row < list->count(); ++row)
            if (list->item(row)->data(Qt::UserRole) == stub.schedules.last().definition.id) list->setCurrentRow(row);
        widget<QPushButton>(dialog, "loomAiCancelReminder")->click();
    });
    enter(dialog, "Cancel committed", "already received", 1);
    wait([&] { return stub.cancels == priorCancels + 2 && !coordinator.busy(); }, "committed cancellation did not settle");
    check(widget<QListWidget>(dialog,"loomAiReminderInbox")->count() == 1 && stub.acknowledgements == priorAcks,
          "cancellation discarded a prior commit or acknowledged the withdrawn occurrence");
    coordinator.setNotifier({});

    // Stop during the owner turn before the worker callback: the old provider must never receive an ACK.
    enter(dialog,"retire", "stored only in original history", 0);
    coordinator.detach();
    coordinator.setScope(QString(64,'f'));
    wait([&] { return !coordinator.busy(); }, "stale delivery not drained");
    check(stub.acknowledgements == priorAcks, "retired scope acknowledged");
    coordinator.setScope(scope);
    coordinator.attach(ref, {});
    wait([&] { return stub.acknowledgements == priorAcks + 1 && !coordinator.busy(); }, "fresh owner did not reconcile delivery");

    // Existing identical occurrence is an idempotent ACK. A conflicting payload must stay pending.
    const auto delivered = stub.schedules.last();
    stub.schedules.last().pendingAtUtcMs = delivered.definition.firstAtUtcMs;
    stub.schedules.last().definition.prompt = "conflicting";
    coordinator.attach(ref, {});
    wait([&] { return !coordinator.busy(); }, "conflict write stalled");
    check(stub.acknowledgements == priorAcks + 1 && stub.schedules.last().pendingAtUtcMs != 0, "conflicting content acknowledged");
    coordinator.stop();
    auto closed = lane.close(); wait([&] { return closed.isReady(); }, "lane shutdown");
}
}
int main(int argc, char** argv)
{
    QApplication app(argc,argv);
    try {
        auto scheduler = std::make_shared<pr::qt::QtScheduler>();
        pr::Kernel kernel(scheduler);
        auto registry = kernel.services();
        auto provider = std::make_shared<Stub>();
        auto binding = registry.stage<ReminderPort>({reminderKey},provider).value();
        check(binding.publish().hasValue(), "provider publish");
        auto ref = registry.find<ReminderPort>({reminderKey}).value();
        uiFlow(ref,*provider);
        ordering(ref,*provider);
        auto close = kernel.close();
        wait([&] { return close.isReady(); }, "kernel retirement");
        check(close.tryResult()->hasValue() && close.tryResult()->value().quiescent, "kernel retained work");
        return 0;
    } catch(const std::exception& error) { std::fprintf(stderr,"%s\n",error.what()); return 1; }
}
