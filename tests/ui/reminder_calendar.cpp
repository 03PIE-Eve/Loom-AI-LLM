#include "reminder_dialog.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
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
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try { inspectCalendar(); return 0; }
    catch (const std::exception& e) { std::fprintf(stderr, "%s\\n", e.what()); return 1; }
}
