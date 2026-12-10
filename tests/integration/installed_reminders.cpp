#include "installed_reminders.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <optional>

namespace {
const QString deliveredTitle = QStringLiteral("复核样本记录");
const QString cancelledTitle = QStringLiteral("已撤回的复核");
const QString prompt = QStringLiteral("核对合成样本 407 的记录。");

void selectConversation(InstalledHost& host)
{
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "saved reminder fixture conversation not listed");
    verify(sessions->topLevelItem(0)->data(0, Qt::UserRole) == QStringLiteral("shared-reminder-conversation"),
           "current history loaded the wrong conversation identity");
    sessions->setCurrentItem(sessions->topLevelItem(0));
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

namespace {
const QString proposalOwner = QStringLiteral("shared-reminder-conversation");
const QString proposalOther = QStringLiteral("separate-reminder-conversation");
const QString originalTitle = QStringLiteral("Local planning seed");
const QString originalBody = QStringLiteral("OWNER-BODY-F4D1E6");
const QString otherTitle = QStringLiteral("Foreign scope 91377");
const QString otherBody = QStringLiteral("FOREIGN-BODY-55744");
const QString proposedTitle = QStringLiteral("Model planning task");
const QString proposedBody = QStringLiteral("SYNTHETIC-PROPOSAL-64551");
const QString revisedTitle = QStringLiteral("Revised planning task");
const QString revisedBody = QStringLiteral("SYNTHETIC-UPDATE-14353");
const QString manualTitle = QStringLiteral("Manually edited planning seed");
const QString manualBody = QStringLiteral("MANUAL-UPDATE-4279");
const QString bodyDateTitle = QStringLiteral("Body date only");
const QString bodyDateText = QStringLiteral("Board meeting scheduled for 2031-05-12T14:15:16Z.");
const auto selectedTime = QDateTime::fromString(QStringLiteral("2031-05-12T14:15:16Z"), Qt::ISODate);
constexpr auto bodyDateDelayMs = 9600000;

void selectProposalConversation(InstalledHost& host, const QString& id)
{
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    QTreeWidgetItem* selected = nullptr;
    until([&] {
        for (int i = 0; i < sessions->topLevelItemCount(); ++i) {
            if (sessions->topLevelItem(i)->data(0, Qt::UserRole).toString() == id) {
                selected = sessions->topLevelItem(i);
                return true;
            }
        }
        return false;
    }, "reminder proposal fixture conversation was not loaded");
    sessions->setCurrentItem(selected);
    until([&] { return control<QPushButton>(host, "loomAiReminders")->isVisible(); },
          "reminder proposal fixture conversation did not expose reminders");
}

void closeReminderDialog(QDialog* dialog)
{
    const QPointer<QDialog> closing(dialog);
    dialog->reject();
    until([&] { return closing.isNull(); }, "installed reminder dialog did not close");
}

QJsonArray storedReminders(const QString& root)
{
    QFile file(QDir(root).filePath("schedule/schedules.json"));
    if (!file.open(QFile::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object().value("entries").toArray();
}

QJsonObject storedReminder(const QString& root, const QString& id)
{
    for (const auto entry : storedReminders(root)) {
        const auto record = entry.toObject();
        if (record.value("id").toString() == id) return record;
    }
    return {};
}

QListWidgetItem* proposalRow(InstalledHost& host, const QString& title)
{
    const auto rows = control<QListWidget>(host, "loomAiReminderSchedules")->findItems(title, Qt::MatchStartsWith);
    return rows.size() == 1 ? rows.first() : nullptr;
}

void sendProposal(InstalledHost& host, const QString& prompt, std::optional<QDateTime> exactTime = {})
{
    auto* manage = control<QPushButton>(host, "loomAiManageReminderByText");
    until([&] { return manage->isVisible() && manage->isEnabled(); }, "model reminder proposal entry was unavailable");
    manage->click();
    auto* dialog = control<QDialog>(host, "loomAiReminderProposalDialog");
    verify(dialog->isVisible(), "model reminder proposal composer did not open");
    auto* input = control<QPlainTextEdit>(host, "loomAiReminderProposalInput");
    input->setPlainText(prompt);
    auto* useExact = control<QCheckBox>(host, "loomAiReminderProposalUseExactTime");
    auto* time = control<QDateTimeEdit>(host, "loomAiReminderProposalExactTime");
    useExact->setChecked(exactTime.has_value());
    if (exactTime) {
        verify(time->isVisible() && time->isEnabled() && time->timeSpec() == Qt::UTC,
               "exact reminder picker did not expose a UTC editor");
        time->setDateTime(*exactTime);
        verify(time->dateTime().toMSecsSinceEpoch() == exactTime->toMSecsSinceEpoch(),
               "exact reminder picker changed the selected UTC instant");
    }
    auto* send = control<QPushButton>(host, "loomAiSendReminderProposal");
    verify(send->isEnabled(), "model reminder proposal could not be sent");
    send->click();
}

QDialog* reviewProposal(QDialog* reminder, const QStringList& fields)
{
    QDialog* review = nullptr;
    until([&] {
        review = reminder->findChild<QDialog*>("loomAiReminderProposalReview");
        return review && review->isVisible();
    }, "approved model output did not open the exact reminder confirmation", 75000);
    auto* details = review->findChild<QPlainTextEdit*>("loomAiReminderProposalDetails");
    verify(details && details->isReadOnly(), "reminder proposal review did not expose read-only details");
    for (const auto& field : fields)
        verify(details->toPlainText().contains(field), "reminder proposal review omitted the exact record");
    return review;
}

void acceptProposal(QDialog* review)
{
    auto* confirm = review->findChild<QPushButton*>("loomAiConfirmReminderProposal");
    verify(confirm && confirm->isEnabled(), "reminder proposal could not be explicitly confirmed");
    confirm->click();
}
}

void exerciseInstalledReminderManagement(InstalledHost& host, const QString& root, const QString& evidence, const QString& phase)
{
    const bool live = qEnvironmentVariable("LOOM_AI_TEST_REMINDER_MANAGEMENT_LIVE") == QStringLiteral("1");
    if (phase == "reminder-management") {
        selectProposalConversation(host, proposalOther);
        auto* foreign = openDialog(host);
        createReminder(host, otherTitle, otherBody, QDateTime::currentDateTime().addSecs(10000));
        closeReminderDialog(foreign);
    }
    selectProposalConversation(host, proposalOwner);
    auto* dialog = openDialog(host);
    auto* schedules = control<QListWidget>(host, "loomAiReminderSchedules");
    auto* management = control<QPushButton>(host, "loomAiManageReminderByText");
    if (phase == "reminder-management-legacy") {
        const auto id = createReminder(host, originalTitle, originalBody, QDateTime::currentDateTime().addSecs(7200));
        verify((!management->isVisible() || !management->isEnabled()) && !storedReminder(root, id).isEmpty(),
               "older packages did not preserve the manual-only reminder flow");
        return;
    }
    if (phase == "reminder-management-reopen") {
        auto* revised = proposalRow(host, revisedTitle);
        verify(schedules->count() == (live ? 2 : 3) && (live || proposalRow(host, bodyDateTitle)) &&
               proposalRow(host, manualTitle) && revised &&
               revised->text().contains(QStringLiteral("已取消")) && !proposalRow(host, otherTitle),
               "cold reopen did not restore the edited and cancelled reminder rows in the original conversation");
        verify(control<QListWidget>(host, "loomAiReminderInbox")->count() == 0,
               "a future or cancelled reminder was delivered after restarting the host");
        verify(dialog->grab().save(QDir(evidence).filePath("reminder-management-reopened.png")),
               "cannot capture restored reminder management");
        return;
    }

    verify(phase == "reminder-management", "unexpected reminder proposal phase");
    const auto seedId = createReminder(host, originalTitle, originalBody, QDateTime::currentDateTime().addSecs(7200));
    const auto seed = storedReminder(root, seedId);
    const auto original = storedReminders(root);
    verify(seed.value("conversation").toString() == proposalOwner && !proposalRow(host, otherTitle),
           "installed reminder proposal began with the wrong conversation scope");

    sendProposal(host, "List the current conversation reminders. Do not modify any of them.");
    until([&] {
        return control<QLabel>(host, "loomAiReminderStatus")->text().contains(QStringLiteral("1 条有效提醒"));
    }, "list suggestion did not present the actual local reminder count", 75000);
    verify(schedules->count() == 1 && storedReminders(root) == original &&
           !dialog->findChild<QDialog*>("loomAiReminderProposalReview"), "listing attempted to modify a reminder");

    sendProposal(host, "Create one reminder. Use the exact title Model planning task and exact reminder prompt SYNTHETIC-PROPOSAL-64551. Use the one-time schedule explicitly selected in the form.", selectedTime);
    auto* review = reviewProposal(dialog, {proposedTitle, proposedBody, QStringLiteral("2031-05-12T14:15:16")});
    verify(schedules->count() == 1 && storedReminders(root) == original,
           "new reminder was applied before approval");
    verify(review->grab().save(QDir(evidence).filePath("reminder-management-confirm.png")), "cannot capture exact reminder approval");
    acceptProposal(review);
    until([&] { return proposalRow(host, proposedTitle); }, "confirming the proposal did not create the reminder");
    const auto id = proposalRow(host, proposedTitle)->data(Qt::UserRole).toString();
    const auto initial = storedReminder(root, id);
    verify(!id.isEmpty() && id != seedId && initial.value("prompt").toString() == proposedBody &&
           initial.value("conversation").toString() == proposalOwner &&
           initial.value("first").toString().toLongLong() == selectedTime.toMSecsSinceEpoch(),
           "approved reminder was not persisted exclusively in its original conversation");

    sendProposal(host, "Update the reminder titled Model planning task. Rename it to the exact title Unapproved candidate 50611. Keep its time and prompt unchanged.");
    review = reviewProposal(dialog, {proposedTitle, QStringLiteral("Unapproved candidate 50611")});
    closeReminderDialog(review);
    verify(storedReminder(root, id) == initial && proposalRow(host, proposedTitle) &&
           !proposalRow(host, QStringLiteral("Unapproved candidate 50611")), "closing the review applied the unapproved edit");

    sendProposal(host, "Update the reminder titled Model planning task. Set the exact title Revised planning task and the exact new prompt SYNTHETIC-UPDATE-14353. Keep its schedule unchanged.");
    review = reviewProposal(dialog, {proposedTitle, revisedTitle, revisedBody});
    verify(storedReminder(root, id) == initial, "model proposal changed a persisted edit before approval");
    acceptProposal(review);
    until([&] { return proposalRow(host, revisedTitle); }, "approved update did not appear in the reminder list");
    const auto revised = storedReminder(root, id);
    verify(proposalRow(host, revisedTitle)->data(Qt::UserRole).toString() == id &&
           revised.value("prompt").toString() == revisedBody && revised.value("first") == initial.value("first") &&
           revised.value("next") == initial.value("next"), "text-only edit changed reminder identity or timing");

    sendProposal(host, "Cancel the reminder titled Revised planning task. Do not alter the other reminder.");
    review = reviewProposal(dialog, {revisedTitle});
    verify(!storedReminder(root, id).value("cancelled").toBool(), "cancel suggestion applied before approval");
    acceptProposal(review);
    until([&] {
        auto* row = proposalRow(host, revisedTitle);
        return row && row->text().contains(QStringLiteral("已取消"));
    }, "approved cancellation did not persist");
    verify(storedReminder(root, id).value("cancelled").toBool() && storedReminder(root, seedId) == seed,
           "approved cancellation affected a different reminder");

    schedules->setCurrentItem(proposalRow(host, originalTitle));
    auto* edit = control<QPushButton>(host, "loomAiEditReminder");
    verify(edit->isEnabled(), "manual edit did not remain available after the proposal sequence");
    edit->click();
    verify(control<QDialog>(host, "loomAiReminderEditDialog")->isVisible() &&
           !control<QCheckBox>(host, "loomAiReminderEditTiming")->isChecked(), "manual edit did not default to keeping timing");
    control<QLineEdit>(host, "loomAiReminderEditTitle")->setText(manualTitle);
    control<QPlainTextEdit>(host, "loomAiReminderEditPrompt")->setPlainText(manualBody);
    control<QPushButton>(host, "loomAiSaveReminderEdit")->click();
    until([&] { return proposalRow(host, manualTitle); }, "manual save did not persist");
    const auto edited = storedReminder(root, seedId);
    verify(edited.value("first") == seed.value("first") && edited.value("next") == seed.value("next") &&
           edited.value("title").toString() == manualTitle && edited.value("prompt").toString() == manualBody,
           "manual save did not retain the original schedule and update both text fields");

    if (!live) {
        const auto before = storedReminders(root);
        const auto started = QDateTime::currentMSecsSinceEpoch();
        sendProposal(host, QStringLiteral("Create one reminder in 160 minutes with exact title Body date only and exact reminder prompt \"%1\". The meeting date in the prompt is only a note.").arg(bodyDateText));
        review = reviewProposal(dialog, {bodyDateTitle, bodyDateText});
        verify(storedReminders(root) == before, "relative reminder was applied before approval");
        acceptProposal(review);
        until([&] { return proposalRow(host, bodyDateTitle); }, "relative reminder was not persisted");
        const auto stored = storedReminder(root, proposalRow(host, bodyDateTitle)->data(Qt::UserRole).toString());
        const auto first = stored.value("first").toString().toLongLong();
        verify(stored.value("prompt").toString() == bodyDateText && first != selectedTime.toMSecsSinceEpoch() &&
               first >= started + bodyDateDelayMs && first <= QDateTime::currentMSecsSinceEpoch() + bodyDateDelayMs,
               "a quoted date in the reminder body overrode the relative proposal time");
    }
}
