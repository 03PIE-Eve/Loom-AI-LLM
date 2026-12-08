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

class ReminderScheduleEditor final : public QWidget {
    Q_OBJECT
public:
    explicit ReminderScheduleEditor(QWidget* parent);
    void setCalendarAvailable(bool available);
    bool isFixed() const;
    bool canSubmitMode() const { return isFixed() || calendarAvailable_; }
    loom_ai::ports::ReminderCalendarRule rule() const;
    qint64 firstAtUtcMs() const;
    qint64 intervalMs() const;
    QString validationError() const;
Q_SIGNALS:
    void changed();
private:
    void showFields();
    void showRow(QWidget* field, bool visible);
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
    bool calendarAvailable_ = false;
};

}
