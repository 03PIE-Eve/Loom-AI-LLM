#include "installed_reminders.hpp"
#include "installed_chat.hpp"

#include <QDateTimeEdit>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>

namespace {
const QString deliveredTitle = QStringLiteral("复核样本记录");
const QString cancelledTitle = QStringLiteral("已撤回的复核");
const QString prompt = QStringLiteral("核对合成样本 407 的记录。");

void selectConversation(InstalledHost& host)
{
    auto* sessions = control<QListWidget>(host, "loomAiSessions");
    until([&] { return sessions->count() == 1; }, "saved reminder fixture conversation not listed");
    verify(sessions->item(0)->data(Qt::UserRole) == QStringLiteral("shared-reminder-conversation"),
           "current history loaded the wrong conversation identity");
    sessions->setCurrentRow(0);
    until([&] { return control<QPushButton>(host, "loomAiReminders")->isVisible(); },
          "conversation did not expose its installed reminder service or committed inbox");
}

QDialog* openDialog(InstalledHost& host)
{
    control<QPushButton>(host, "loomAiReminders")->click();
    auto* dialog = control<QDialog>(host, "loomAiReminderDialog");
    verify(dialog->isVisible(), "reminder dialog did not open");
    return dialog;
}

QString createReminder(InstalledHost& host, const QString& title, const QString& body, const QDateTime& first)
{
    control<QLineEdit>(host, "loomAiReminderTitle")->setText(title);
    control<QPlainTextEdit>(host, "loomAiReminderPrompt")->setPlainText(body);
    control<QDateTimeEdit>(host, "loomAiReminderFirst")->setDateTime(first);
    control<QSpinBox>(host, "loomAiReminderInterval")->setValue(0);
    auto* create = control<QPushButton>(host, "loomAiCreateReminder");
    verify(create->isEnabled(), "one-time reminder creation unavailable");
    create->click();
    auto* schedules = control<QListWidget>(host, "loomAiReminderSchedules");
    until([&] { return schedules->findItems(title, Qt::MatchStartsWith).size() == 1; },
          "created reminder did not appear in its conversation schedule");
    auto* row = schedules->findItems(title, Qt::MatchStartsWith).first();
    schedules->setCurrentItem(row);
    const auto id = row->data(Qt::UserRole).toString();
    verify(!id.isEmpty(), "scheduled reminder has no durable identity");
    return id;
}

QListWidget* waitForInbox(InstalledHost& host, const QJsonObject& expected)
{
    auto* inbox = control<QListWidget>(host, "loomAiReminderInbox");
    until([&] {
        return inbox->count() == 1 && inbox->item(0)->data(Qt::UserRole) == expected["id"].toString() &&
               inbox->item(0)->data(Qt::UserRole + 1).toLongLong() == expected["due"].toString().toLongLong() &&
               control<QPlainTextEdit>(host, "loomAiReminderBody")->toPlainText() == prompt;
    }, "expected exactly the original reminder identity, occurrence and prompt in the inbox");
    return inbox;
}
} // namespace

QDialog* openInstalledReminders(InstalledHost& host)
{
    selectConversation(host);
    return openDialog(host);
}

void exerciseInstalledReminders(InstalledHost& host, const QString& root, const QString& evidence, const QString& phase)
{
    if (phase.startsWith("reminder-init")) {
        until([&] { return control<QPushButton>(host, "loomAiOpenHistory")->isHidden(); }, "test history database did not open");
        return;
    }
    const QDir trial(root);
    auto* dialog = openInstalledReminders(host);
    auto* schedules = control<QListWidget>(host, "loomAiReminderSchedules");
    const QString bell = QStringLiteral("会话提醒 · ") + deliveredTitle;
    if (phase == "reminder-check-other") {
        verify(schedules->count() == 0 && control<QListWidget>(host, "loomAiReminderInbox")->count() == 0 &&
               host.notificationTexts().count(bell) == 0, "foreign history received a reminder for the same conversation ID");
        return;
    }
    const auto due = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch() + 8);
    QFile identity(trial.filePath("occurrence.json"));
    if (phase == "reminder-create") {
        const auto id = createReminder(host, deliveredTitle, prompt, due);
        const auto bytes = QJsonDocument(QJsonObject{{"id", id}, {"due", QString::number(due.toMSecsSinceEpoch())}}).toJson();
        verify(identity.open(QIODevice::WriteOnly) && identity.write(bytes) == bytes.size(), "cannot record the scheduled occurrence");
        verify(control<QListWidget>(host, "loomAiReminderInbox")->count() == 0, "scheduled reminder was delivered before its time");
        verify(dialog->grab().save(QDir(evidence).filePath("reminders-scheduled.png")), "cannot capture scheduled reminder");
        return;
    }
    verify(identity.open(QIODevice::ReadOnly), "cannot read scheduled reminder identity");
    const auto expected = QJsonDocument::fromJson(identity.readAll()).object();
    waitForInbox(host, expected);
    if (phase == "reminder-deliver") {
        until([&] { return host.notificationTexts().count(bell) == 1; }, "new inbox occurrence was not published exactly once to the desktop bell");
        const auto other = createReminder(host, cancelledTitle, QStringLiteral("此项已取消。"), due);
        verify(other != expected["id"].toString(), "second reminder reused the delivered reminder identity");
        auto* cancel = control<QPushButton>(host, "loomAiCancelReminder");
        verify(cancel->isEnabled(), "future reminder could not be cancelled");
        cancel->click();
        until([&] {
            const auto rows = schedules->findItems(cancelledTitle, Qt::MatchStartsWith);
            return rows.size() == 1 && rows.first()->text().contains(QStringLiteral("已取消"));
        }, "second reminder did not reach cancelled state");
        waitForInbox(host, expected);
        verify(dialog->grab().save(QDir(evidence).filePath("reminders-delivered.png")), "cannot capture delivered reminder");
        return;
    }
    verify(phase == "reminder-reopen", "unknown reminder scenario");
    const auto cancelled = schedules->findItems(cancelledTitle, Qt::MatchStartsWith);
    verify(cancelled.size() == 1 && cancelled.first()->text().contains(QStringLiteral("已取消")) &&
           host.notificationTexts().count(bell) == 0, "cold reopen repeated delivery or forgot cancellation");
    QPointer<QDialog> previousDialog(dialog);
    dialog->reject();
    until([&] { return previousDialog.isNull(); }, "first reminder dialog did not close");
    host.setEnabled(QStringLiteral("org.loom.ai.harness"), false);
    until([&] { return control<QPushButton>(host, "loomAiReminders")->isVisible(); }, "stored reminder unavailable without Harness");
    const auto originalDraft = QStringLiteral("已有草稿。");
    control<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(originalDraft);
    dialog = openDialog(host);
    waitForInbox(host, expected);
    verify(!control<QLineEdit>(host, "loomAiReminderTitle")->isEnabled(), "scheduling remained enabled after retiring Harness");
    verify(dialog->grab().save(QDir(evidence).filePath("reminders-llm-only.png")), "cannot capture restored inbox");
    control<QPushButton>(host, "loomAiUseReminder")->click();
    const auto draft = control<QPlainTextEdit>(host, "loomAiPrompt")->toPlainText();
    verify(draft.startsWith(originalDraft) && draft.endsWith(prompt) &&
           control<QPushButton>(host, "loomAiSend")->isEnabled(), "using the reminder did not preserve the unsent draft");
}
