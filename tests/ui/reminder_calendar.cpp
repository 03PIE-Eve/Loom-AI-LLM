#include "reminder_dialog.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimeEdit>
#include <cstdio>
#include <stdexcept>

using namespace loom::ai::ui;
namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

template<class T> T* field(QWidget& root, const char* name)
{
    auto* found = root.findChild<T*>(name);
    check(found, name);
    return found;
}

void inspectCalendar()
{
    ReminderDialog dialog(nullptr);
    dialog.display(true, false, {}, {}, {});
    dialog.show();
    auto* kind = field<QComboBox>(dialog, "loomAiReminderKind");
    auto* clock = field<QTimeEdit>(dialog, "loomAiReminderClock");
    auto* first = field<QDateTimeEdit>(dialog, "loomAiReminderFirst");
    auto* zone = field<QComboBox>(dialog, "loomAiReminderZone");
    auto* cron = field<QLineEdit>(dialog, "loomAiReminderCron");
    auto* create = field<QPushButton>(dialog, "loomAiCreateReminder");
    auto* status = field<QLabel>(dialog, "loomAiReminderStatus");
    check(!kind->isVisible() && first->isVisible() && !zone->isVisible(), "legacy service form");
    dialog.display(true, true, {}, {}, {});
    auto* policy = field<QLabel>(dialog, "loomAiReminderPolicy");
    check(kind->isVisible() && policy->isVisible() && policy->text().contains(QStringLiteral("最近一次")) &&
          policy->text().contains(QStringLiteral("回拨")), "calendar menu or delivery policy missing");
    using namespace loom_ai::ports;
    QString id;
    ReminderCalendarRule saved{};
    int submissions = 0;
    QObject::connect(&dialog, &ReminderDialog::calendarRequested,
        [&](QString request, QString title, QString body, ReminderCalendarRule rule) {
            check(title == "Daily" && body == "note", "user content changed");
            id = request; saved = rule; ++submissions;
        });
    field<QLineEdit>(dialog,"loomAiReminderTitle")->setText("Daily");
    field<QPlainTextEdit>(dialog,"loomAiReminderPrompt")->setPlainText("note");
    kind->setCurrentIndex(kind->findData("daily"));
    zone->setCurrentText("America/New_York");
    clock->setTime(QTime(9, 5));
    check(!first->isVisible() && clock->isVisible() && zone->isVisible() && !cron->isVisible(), "daily fields");
    create->click();
    check(submissions == 1 && saved.kind == ReminderCalendarKind::Daily && saved.hour == 9 && saved.minute == 5 && !saved.weekdays && saved.expression.isEmpty() && saved.timeZone == "America/New_York", "daily projection");
    const auto firstId = id;
    create->click();
    check(submissions == 2 && id == firstId, "retry generated a different request");
    kind->setCurrentIndex(kind->findData("weekly"));
    create->click();
    check(submissions == 2 && !status->text().isEmpty(), "weekly accepted empty selection");
    field<QCheckBox>(dialog,"loomAiReminderDay2")->setChecked(true);
    field<QCheckBox>(dialog,"loomAiReminderDay7")->setChecked(true);
    create->click();
    check(submissions == 3 && saved.kind == ReminderCalendarKind::Weekly && saved.weekdays == 66 &&
          saved.hour == 9 && saved.minute == 5 && id != firstId, "multi-day projection");
    const auto weekly = calendarLabel(saved);
    check(weekly.summary == QStringLiteral("每周 周二、周日 09:05") && weekly.zone == "America/New_York", "weekdays mislabeled");
    kind->setCurrentIndex(kind->findData("cron"));
    cron->setText("0 8 *");
    create->click();
    check(submissions == 3 && status->text().contains("Cron"), "invalid field count");
    cron->setText("*/15 9-17 * * 1-5");
    create->click();
    check(submissions == 4 && saved.kind == ReminderCalendarKind::Cron && saved.expression == "*/15 9-17 * * 1-5" && !saved.weekdays && !saved.hour && !saved.minute, "raw cron projection");
    dialog.display(true, false, {}, {}, {});
    check(!create->isEnabled() && kind->currentData() == "cron" && cron->text() == saved.expression,
          "retirement silently changed draft into another mode");
    kind->setCurrentIndex(0);
    check(!kind->isVisible() && first->isVisible() && create->isEnabled(), "legacy form after retirement");
}

void inspectManualEdit()
{
    using namespace loom_ai::ports;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    ReminderCalendarRule weekly{ReminderCalendarKind::Weekly, "America/New_York", 14, 10, 66, {}};
    ReminderCalendarEntry original{{{"history", "schedule", "discussion", "Review", "Original notes", now - 60000, 0},
                                    now + 600000, 0, 0, false}, weekly};
    ReminderDialog dialog(nullptr);
    dialog.show();
    dialog.display(true, true, {original.entry}, {{QStringLiteral("schedule"), calendarLabel(weekly)}}, {});
    auto* list = field<QListWidget>(dialog, "loomAiReminderSchedules");
    list->setCurrentRow(0);
    auto* editButton = field<QPushButton>(dialog, "loomAiEditReminder");
    check(editButton->isHidden() && field<QPushButton>(dialog, "loomAiCancelReminder")->isEnabled(),
          "management action affected legacy reminder cancellation");
    dialog.display(true, true, {original.entry}, {{QStringLiteral("schedule"), calendarLabel(weekly)}},
                   {}, {{QStringLiteral("schedule"), original}});
    check(editButton->isVisible() && editButton->isEnabled(), "management did not expose the selected edit");
    editButton->click();
    auto* editor = field<QDialog>(dialog, "loomAiReminderEditDialog");
    auto* title = field<QLineEdit>(*editor, "loomAiReminderEditTitle");
    auto* prompt = field<QPlainTextEdit>(*editor, "loomAiReminderEditPrompt");
    auto* timing = field<QCheckBox>(*editor, "loomAiReminderEditTiming");
    auto* save = field<QPushButton>(*editor, "loomAiSaveReminderEdit");
    check(title->text() == "Review" && prompt->toPlainText() == "Original notes" && !timing->isChecked(),
          "editor did not initialize the existing description");

    ReminderCalendarEntry expected;
    ReminderEdit change;
    int submissions = 0;
    QObject::connect(&dialog, &ReminderDialog::editRequested, [&](ReminderCalendarEntry snapshot, ReminderEdit edit) {
        expected = std::move(snapshot);
        change = std::move(edit);
        ++submissions;
    });
    title->setText("Review changes");
    auto refreshed = original;
    refreshed.entry.nextAtUtcMs += 60000;
    dialog.display(true, true, {refreshed.entry}, {{QStringLiteral("schedule"), calendarLabel(weekly)}},
                   {}, {{QStringLiteral("schedule"), refreshed}});
    save->click();
    check(submissions == 1 && expected.entry.nextAtUtcMs == original.entry.nextAtUtcMs &&
          expected.calendar && expected.calendar->weekdays == 66 &&
          expected.entry.definition.conversationId == "discussion" && expected.entry.definition.scope == "history" &&
          change.title == "Review changes" && change.prompt == "Original notes" && !change.timing,
          "description edit changed time or substituted the refreshed snapshot");
    dialog.editFailed("stale schedule");
    check(editor->isVisible() && save->isEnabled() &&
          field<QLabel>(*editor, "loomAiReminderEditStatus")->text() == "stale schedule",
          "failed edit discarded the draft or left save unavailable");
    timing->setChecked(true);
    auto* kind = field<QComboBox>(*editor, "loomAiReminderKind");
    auto* zone = field<QComboBox>(*editor, "loomAiReminderZone");
    check(kind->currentData() == "weekly" && zone->currentText() == weekly.timeZone &&
          field<QCheckBox>(*editor, "loomAiReminderDay2")->isChecked() &&
          field<QCheckBox>(*editor, "loomAiReminderDay7")->isChecked(), "editable weekly rule was not restored");
    kind->setCurrentIndex(kind->findData("cron"));
    field<QLineEdit>(*editor, "loomAiReminderCron")->setText("0 8 *");
    save->click();
    check(submissions == 1, "malformed edit timing was submitted");
    field<QLineEdit>(*editor, "loomAiReminderCron")->setText("10 14 * * 2,0");
    dialog.display(true, false, {refreshed.entry}, {}, {}, {});
    check(!save->isEnabled() && kind->currentData() == "cron", "retired management service left a writable edit");
    dialog.display(true, true, {refreshed.entry}, {{QStringLiteral("schedule"), calendarLabel(weekly)}},
                   {}, {{QStringLiteral("schedule"), refreshed}});
    save->click();
    check(submissions == 2 && expected.entry.nextAtUtcMs == original.entry.nextAtUtcMs && change.timing &&
          !change.timing->firstAtUtcMs && !change.timing->intervalMs && change.timing->calendar &&
          change.timing->calendar->kind == ReminderCalendarKind::Cron &&
          change.timing->calendar->expression == "10 14 * * 2,0", "calendar edit did not preserve the original identity");
    dialog.edited();
    check(!editor->isVisible(), "successful edit did not close its editor");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    auto fixed = original;
    fixed.calendar.reset();
    fixed.entry.definition.intervalMs = 120000;
    fixed.entry.nextAtUtcMs = (now / 1000) * 1000 + 600000;
    dialog.display(true, false, {fixed.entry}, {}, {}, {{QStringLiteral("schedule"), fixed}});
    editButton->click();
    editor = field<QDialog>(dialog, "loomAiReminderEditDialog");
    field<QCheckBox>(*editor, "loomAiReminderEditTiming")->setChecked(true);
    auto* first = field<QDateTimeEdit>(*editor, "loomAiReminderFirst");
    auto* interval = field<QSpinBox>(*editor, "loomAiReminderInterval");
    check(first->dateTime().toMSecsSinceEpoch() == fixed.entry.nextAtUtcMs && interval->value() == 2,
          "fixed edit did not restore the next eligible time and interval");
    interval->setValue(3);
    field<QPushButton>(*editor, "loomAiSaveReminderEdit")->click();
    check(submissions == 3 && change.timing && !change.timing->calendar &&
          change.timing->firstAtUtcMs == fixed.entry.nextAtUtcMs && change.timing->intervalMs == 180000,
          "fixed timing edit silently changed the selected occurrence");
    dialog.edited();
}

void inspectProposals()
{
    ReminderDialog dialog(nullptr);
    dialog.display(true, true, {}, {}, {});
    dialog.show();
    auto* manage = field<QPushButton>(dialog, "loomAiManageReminderByText");
    check(manage->isHidden(), "legacy provider advertised model proposals");
    dialog.setProposalAvailable(true);
    check(!manage->isEnabled(), "proposal accepted an unidentified model route");
    dialog.setProposalDestination("local-model", "http://127.0.0.1:8000/v1/chat/completions");
    dialog.setProposalPending(true);
    check(!manage->isEnabled(), "pending request permitted another proposal");
    dialog.setProposalPending(false);
    QString request;
    QDateTime requestedTime;
    QObject::connect(&dialog, &ReminderDialog::proposalRequested, [&](const QString& value, const QDateTime& exactTime) {
        request = value;
        requestedTime = exactTime;
    });
    manage->click();
    auto* composer = field<QDialog>(dialog, "loomAiReminderProposalDialog");
    const auto scope = field<QLabel>(*composer, "loomAiReminderProposalScope")->text();
    check(scope.contains("local-model") && scope.contains("http://127.0.0.1:8000") &&
          scope.contains(QStringLiteral("标题与时间")), "model scope and route were not visible");
    auto* send = field<QPushButton>(*composer, "loomAiSendReminderProposal");
    check(!send->isEnabled(), "blank command enabled sending");
    const auto input = QStringLiteral("修改晚间提醒");
    field<QPlainTextEdit>(*composer, "loomAiReminderProposalInput")->setPlainText(input);
    send->click();
    check(request == input && !requestedTime.isValid() && !composer->isVisible(), "proposal did not preserve optional timing");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    dialog.status("Model unavailable");
    manage->click();
    composer = field<QDialog>(dialog, "loomAiReminderProposalDialog");
    check(field<QPlainTextEdit>(*composer, "loomAiReminderProposalInput")->toPlainText() == input,
          "model error cleared the proposal draft");
    auto* time = field<QDateTimeEdit>(*composer, "loomAiReminderProposalExactTime");
    check(time->isHidden(), "optional reminder time picker was open by default");
    field<QCheckBox>(*composer, "loomAiReminderProposalUseExactTime")->setChecked(true);
    const auto exact = QDateTime::fromString("2031-05-12T14:15:16.123Z", Qt::ISODateWithMs);
    time->setDateTime(exact);
    field<QPushButton>(*composer, "loomAiSendReminderProposal")->click();
    check(requestedTime.toUTC().toString(Qt::ISODateWithMs) == "2031-05-12T14:15:16.123Z",
          "proposal altered the selected UTC instant");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QVector<bool> decisions;
    const QString details = QStringLiteral("<update>\n本会话 · 18:00 UTC");
    const auto decide = [&](bool approved) { decisions.append(approved); };
    dialog.reviewProposal(QStringLiteral("修改提醒"), details, decide);
    auto* review = field<QDialog>(dialog, "loomAiReminderProposalReview");
    check(field<QPlainTextEdit>(*review, "loomAiReminderProposalDetails")->toPlainText() == details && decisions.isEmpty(),
          "proposal review omitted literal changes or approved automatically");
    dialog.setProposalDestination("another-model", "http://127.0.0.1:8000/v1/chat/completions");
    check(decisions == QVector<bool>{false} && !review->isVisible(), "stale route retained model approval");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    dialog.reviewProposal(QStringLiteral("修改提醒"), details, decide);
    review = field<QDialog>(dialog, "loomAiReminderProposalReview");
    field<QPushButton>(*review, "loomAiConfirmReminderProposal")->click();
    check(decisions == QVector<bool>{false, true}, "confirmed changes were not delivered exactly once");
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try { inspectCalendar(); inspectManualEdit(); inspectProposals(); return 0; }
    catch (const std::exception& e) { std::fprintf(stderr, "%s\\n", e.what()); return 1; }
}
