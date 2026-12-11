#pragma once

#include <loom_ai/reminder_calendar.hpp>
#include <QWidget>
#include <array>

class QCheckBox;
class QComboBox;
class QDateTimeEdit;
class QFormLayout;
class QLabel;
class QLineEdit;
class QSpinBox;
class QTimeEdit;

namespace loom::ai::ui {

struct CalendarLabel {
    QString summary, zone;
    bool operator==(const CalendarLabel& other) const { return summary == other.summary && zone == other.zone; }
};
CalendarLabel calendarLabel(const loom_ai::ports::ReminderCalendarRule& rule);

class ReminderScheduleEditor final : public QWidget {
    Q_OBJECT
public:
    enum class Mode { Reminder, Workflow, TemplateWorkflow };
    explicit ReminderScheduleEditor(QWidget* parent, Mode mode = Mode::Reminder);
    void setCalendarAvailable(bool available);
    void setFixedAvailable(bool available);
    void setSchedule(qint64 firstAtUtcMs, qint64 intervalMs,
                     const std::optional<loom_ai::ports::ReminderCalendarRule>& calendar);
    bool isFixed() const;
    bool canSubmitMode() const { return isFixed() ? fixedAvailable_ : calendarAvailable_; }
    loom_ai::ports::ReminderCalendarRule rule() const;
    qint64 firstAtUtcMs() const;
    qint64 intervalMs() const;
    QString validationError() const;
Q_SIGNALS:
    void changed();
private:
    void showFields();
    void showRow(QWidget* field, bool visible);
    const Mode mode_;
    QFormLayout* fields_;
    QComboBox* kind_;
    QDateTimeEdit* first_;
    QSpinBox* interval_;
    QTimeEdit* clock_;
    QWidget* days_;
    std::array<QCheckBox*, 7> weekdays_;
    QLineEdit* cron_;
    QComboBox* zone_;
    QLabel* policy_;
    bool fixedAvailable_ = true;
    bool calendarAvailable_ = false;
};

}
