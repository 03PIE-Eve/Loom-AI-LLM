#include "reminder_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/reminder_session.hpp>
#include <QAbstractButton>
#include <QAction>
#include <QDateTimeEdit>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class ReminderCases {
public:
    explicit ReminderCases(InstalledHost& host)
        : page(host.chat()), reminders(host.service<ReminderSessionPort>({reminderSessionKey}))
    {
        checked(host.service<SessionPort>({sessionKey}).withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& current) { state = current; });
        }));
        verify(page && listener && !state.selectedId.isEmpty() && !state.busy && state.turns.size() == 3,
               "expected an idle synthetic conversation for reminder testing");
    }

    void exercise()
    {
        const auto initial = read();
        verify(initial.proposalAvailable && initial.rows.isEmpty() && initial.inbox.isEmpty(), "expected a clean reminder scope");
        auto* composer = control<QPlainTextEdit>("LoomAiComposer");
        composer->setPlainText("/reminder");
        click("LoomAiSend");
        const QPointer<QDialog> dialog = control<QDialog>("LoomAiReminderDialog");
        create("读书会", "准备两本书", 300);
        const auto first = read().rows.first().entry;
        auto* list = control<QListWidget>("LoomAiReminderSchedules");
        verify(list->count() == 1 && list->item(0)->data(Qt::UserRole).toString() == first.definition.id,
               "created reminder did not reach the schedule");
        list->setCurrentRow(0);
        click("LoomAiEditReminder");
        control<QLineEdit>("LoomAiReminderEditTitle")->setText("绘本分享会");
        control<QPlainTextEdit>("LoomAiReminderEditPrompt")->setPlainText("准备三本绘本");
        click("LoomAiSaveReminderEdit");
        until([&] { return !visible<QDialog>("LoomAiReminderEditDialog"); }, "edited reminder did not settle");
        const auto edited = read().rows.first().entry;
        verify(edited.definition.id == first.definition.id && edited.definition.title == "绘本分享会" &&
               edited.definition.prompt == "准备三本绘本" && first.nextAtUtcMs == edited.nextAtUtcMs,
               "editing the title and prompt changed the schedule");
        proposal(edited, false);
        proposal(edited, true);
        std::cout << "Created and edited a reminder, denied one model suggestion and confirmed another.\n" << std::flush;

        const QString prompt = "请核对合成活动签到表";
        const auto due = create("核对签到表", prompt, 4);
        dialog->reject();
        until([&] { return !dialog; }, "reminder dialog did not close");
        const QString draft = "未发送的原始草稿";
        composer->setPlainText(draft);
        until([&] { return !read().inbox.isEmpty(); }, "no reminder was delivered with the dialog closed", 20000);
        const auto inbox = read().inbox;
        verify(inbox.size() == 1 && inbox.first().prompt == prompt && inbox.first().dueAtUtcMs == due &&
               composer->toPlainText() == draft, "delivery changed the draft or produced the wrong reminder");

        click("LoomAiMore");
        auto* menu = control<QMenu>("LoomAiActions");
        auto* action = menu->findChild<QAction*>("LoomAiReminders");
        verify(action && action->isEnabled(), "missing reminder menu action");
        action->trigger();
        menu->close();
        auto* messages = control<QListWidget>("LoomAiReminderInbox");
        verify(messages->count() == 1 && messages->item(0)->data(Qt::UserRole).toString() == inbox.first().id,
               "reminder inbox does not show the single delivery");
        messages->setCurrentRow(0);
        verify(control<QPlainTextEdit>("LoomAiReminderBody")->toPlainText() == prompt, "wrong delivery preview");
        verify(control<QDialog>("LoomAiReminderDialog")->grab().save("start-reminder.png"), "cannot capture reminder");
        click("LoomAiUseReminder");
        until([&] { return !visible<QDialog>("LoomAiReminderDialog"); }, "delivery did not return to the draft");
        verify(composer->toPlainText() == draft + "\n" + prompt && state.selectedId == initial.sessionId &&
               !state.busy && state.turns.size() == 3 && !visible<QAbstractButton>("LoomAiStop"),
               "using a reminder submitted a message or overwrote the draft");
        composer->clear();
        std::cout << "Delivered once while closed, then appended to the draft without starting a run.\n" << std::flush;
    }

private:
    ReminderSnapshot read() const
    {
        ReminderSnapshot result;
        checked(reminders.withService([&](ReminderSessionPort& service) { result = service.reminders(); }));
        if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
        verify(result.available && !result.historyId.isEmpty() && result.sessionId == state.selectedId &&
               !state.busy && state.turns.size() == 3, "reminder scope changed or started a run");
        return result;
    }

    template<class T>
    T* visible(const char* name) const
    {
        for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
            if (item->isVisible()) return item;
        return nullptr;
    }

    template<class T>
    T* control(const char* id) const
    {
        T* found = nullptr;
        until([&] { found = visible<T>(id); return found && found->isEnabled(); }, id);
        return found;
    }

    void click(const char* id) const { control<QAbstractButton>(id)->click(); }

    qint64 create(const QString& title, const QString& prompt, int seconds)
    {
        const auto count = read().rows.size();
        control<QLineEdit>("LoomAiReminderTitle")->setText(title);
        control<QPlainTextEdit>("LoomAiReminderPrompt")->setPlainText(prompt);
        auto* date = control<QDateTimeEdit>("LoomAiReminderFirst");
        date->setDateTime(QDateTime::currentDateTime().addSecs(seconds));
        const auto due = date->dateTime().toMSecsSinceEpoch();
        click("LoomAiCreateReminder");
        until([&] { return read().rows.size() == count + 1 && control<QLineEdit>("LoomAiReminderTitle")->text().isEmpty(); },
              "reminder was not created");
        return due;
    }

    void proposal(const ReminderEntry& edited, bool approve)
    {
        click("LoomAiManageReminderByText");
        const auto aliases = control<QPlainTextEdit>("LoomAiReminderProposalReferences")->toPlainText();
        verify(aliases.contains("R1") && aliases.contains(edited.definition.title) && !aliases.contains(edited.definition.prompt),
               "model suggestion aliases should disclose only the active title");
        control<QPlainTextEdit>("LoomAiReminderProposalInput")->setPlainText("取消编号为 R1 的绘本分享会提醒。");
        click("LoomAiSendReminderProposal");
        until([&] {
            if (visible<QDialog>("LoomAiReminderProposalReview")) return true;
            auto* status = visible<QLabel>("LoomAiReminderStatus");
            auto* send = visible<QAbstractButton>("LoomAiManageReminderByText");
            if (send && send->isEnabled() && status && !status->text().isEmpty())
                throw std::runtime_error(status->text().toStdString());
            return false;
        }, "model produced no reminder review", 75000);
        const QPointer<QDialog> dialog = control<QDialog>("LoomAiReminderProposalReview");
        verify(control<QPlainTextEdit>("LoomAiReminderProposalDetails")->toPlainText().contains(edited.definition.title),
               "model suggestion targeted a different reminder");
        const auto unchanged = [&] {
            const auto rows = read().rows;
            return rows.size() == 1 && !rows.first().entry.cancelled &&
                   rows.first().entry.definition.id == edited.definition.id && rows.first().entry.nextAtUtcMs == edited.nextAtUtcMs;
        };
        verify(unchanged(), "an unconfirmed model suggestion changed the schedule");
        if (!approve) {
            dialog->reject();
            until([&] { return !dialog; }, "suggestion review did not close");
            verify(unchanged(), "denied model suggestion was applied");
            return;
        }
        verify(dialog->grab().save("start-reminder-review.png"), "cannot capture reminder review");
        click("LoomAiConfirmReminderProposal");
        until([&] {
            const auto rows = read().rows;
            return !dialog && rows.size() == 1 && rows.first().entry.definition.id == edited.definition.id &&
                   rows.first().entry.cancelled;
        }, "confirmed cancellation was not applied");
    }

    QWidget* page;
    plugin_runtime::ServiceRef<ReminderSessionPort> reminders;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exerciseReminders(InstalledHost& host)
{
    ReminderCases(host).exercise();
}
