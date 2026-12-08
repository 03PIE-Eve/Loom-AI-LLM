#include "installed_reminders.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>

namespace {
QListWidgetItem* calendarRow(InstalledHost& host, const QString& title)
{
    auto* schedules = control<QListWidget>(host, "loomAiReminderSchedules");
    until([&] { return schedules->findItems(title, Qt::MatchStartsWith).size() == 1; }, "calendar reminder not listed");
    return schedules->findItems(title, Qt::MatchStartsWith).first();
}

void createRule(InstalledHost& host, const QJsonObject& rule)
{
    auto* kind = control<QComboBox>(host, "loomAiReminderKind");
    const auto mode = rule["kind"].toString();
    const auto index = kind->findData(mode);
    verify(kind->isVisible() && index >= 0, "new Harness did not expose the selected calendar mode");
    kind->setCurrentIndex(index);
    auto* zone = control<QComboBox>(host, "loomAiReminderZone");
    verify(zone->isVisible() && control<QLabel>(host, "loomAiReminderPolicy")->isVisible(), "calendar zone or DST policy unavailable");
    zone->setCurrentText(rule["zone"].toString());
    if (mode == "cron") {
        auto* expression = control<QLineEdit>(host, "loomAiReminderCron");
        verify(expression->isVisible(), "Cron editor unavailable");
        expression->setText(rule["expression"].toString());
    } else {
        auto* clock = control<QTimeEdit>(host, "loomAiReminderClock");
        verify(clock->isVisible(), "calendar clock unavailable");
        clock->setTime(QTime::fromString(rule["clock"].toString(), "HH:mm"));
        if (mode == "weekly") {
            const auto days = rule["days"].toArray();
            for (int day = 1; day <= 7; ++day) {
                const auto name = "loomAiReminderDay" + QByteArray::number(day);
                auto* box = control<QCheckBox>(host, name.constData());
                verify(box->isVisible(), "weekly ISO weekday selector unavailable");
                box->setChecked(days.contains(day));
            }
        }
    }
    control<QLineEdit>(host, "loomAiReminderTitle")->setText(rule["title"].toString());
    control<QPlainTextEdit>(host, "loomAiReminderPrompt")->setPlainText(rule["prompt"].toString());
    auto* create = control<QPushButton>(host, "loomAiCreateReminder");
    verify(create->isEnabled(), "calendar reminder could not be submitted");
    create->click();
    calendarRow(host, rule["title"].toString());
}
} // namespace

void exerciseInstalledCalendar(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    auto* dialog = openInstalledReminders(host);
    auto* kind = control<QComboBox>(host, "loomAiReminderKind");
    if (phase == "calendar-old") {
        verify(!kind->isVisible() && control<QDateTimeEdit>(host, "loomAiReminderFirst")->isVisible() &&
               control<QSpinBox>(host, "loomAiReminderInterval")->isVisible() &&
               !control<QComboBox>(host, "loomAiReminderZone")->isVisible(), "previous Harness exposed the wrong scheduling form");
        verify(dialog->grab().save(QDir(evidence).filePath("calendar-legacy.png")), "cannot capture earlier Harness editor");
        return;
    }

    QFile fixture(QDir(trial).filePath("calendar.json"));
    verify(fixture.open(QIODevice::ReadOnly), "missing calendar fixture");
    const auto rules = QJsonDocument::fromJson(fixture.readAll()).array();
    verify(kind->isVisible() && rules.size() == 3, "calendar acceptance needs three rules and the installed calendar service");
    auto* schedules = control<QListWidget>(host, "loomAiReminderSchedules");
    auto* inbox = control<QListWidget>(host, "loomAiReminderInbox");
    const bool afterDue = phase == "calendar-deliver" || phase == "calendar-final";
    for (const auto& item : rules) {
        const auto rule = item.toObject();
        const auto mode = rule["kind"].toString();
        const auto title = rule["title"].toString();
        if (phase == "calendar-create") createRule(host, rule);
        const auto due = afterDue && mode == "cron" ? rule["following"].toString() : rule["local"].toString();
        const auto state = phase == "calendar-final" && mode == "weekly"
            ? QStringLiteral("已取消") : QStringLiteral("下次 ") + due;
        until([&] {
            const auto rows = schedules->findItems(title, Qt::MatchStartsWith);
            return rows.size() == 1 && rows.first()->text().contains(state);
        }, "schedule did not display the expected state and next local occurrence");
        auto* row = calendarRow(host, title);
        verify(row->text().contains(rule["label"].toString()) && row->text().contains(rule["zone"].toString()) &&
               !row->data(Qt::UserRole).toString().isEmpty(), "calendar rule, zone or identity missing from schedule");
        if (phase == "calendar-deliver" && mode == "weekly") {
            schedules->setCurrentItem(row);
            auto* cancel = control<QPushButton>(host, "loomAiCancelReminder");
            verify(cancel->isEnabled(), "future weekly calendar could not be cancelled");
            cancel->click();
            until([&] {
                const auto rows = schedules->findItems(title, Qt::MatchStartsWith);
                return rows.size() == 1 && rows.first()->text().contains(QStringLiteral("已取消"));
            }, "weekly rule remained active after cancellation");
        }
        if (afterDue && mode == "cron") {
            const auto id = row->data(Qt::UserRole).toString();
            until([&] {
                return inbox->count() == 1 && inbox->item(0)->data(Qt::UserRole) == id &&
                       inbox->item(0)->data(Qt::UserRole + 1).toLongLong() == rule["epoch"].toString().toLongLong() &&
                       control<QPlainTextEdit>(host, "loomAiReminderBody")->toPlainText() == rule["prompt"].toString();
            }, "calendar inbox did not preserve the exact Cron occurrence");
            const auto bell = QStringLiteral("会话提醒 · ") + title;
            const auto count = phase == "calendar-deliver" ? 1 : 0;
            until([&] { return host.notificationTexts().count(bell) == count; }, "calendar desktop delivery count mismatch");
        }
    }
    verify(schedules->count() == rules.size() && (afterDue || inbox->count() == 0), "installed calendar contains an extra schedule or early delivery");
    if (phase == "calendar-create" || phase == "calendar-deliver") {
        verify(dialog->grab().save(QDir(evidence).filePath(phase + ".png")), "cannot capture installed calendar");
    }
}
