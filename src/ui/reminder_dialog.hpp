#pragma once
#include "reminder_schedule_editor.hpp"
#include <QDialog>

#include <QHash>
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QGroupBox;

namespace loom::ai::ui {
struct ReminderMessage { QString id, title, prompt; qint64 dueAtUtcMs; };

class ReminderDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ReminderDialog(QWidget* parent);
    void display(bool service, bool calendar, const QVector<loom_ai::ports::ReminderEntry>&,
                 const QHash<QString, CalendarLabel>& rules, const QVector<ReminderMessage>&);
    void status(const QString& text);
    void created();
Q_SIGNALS:
    void createRequested(QString id, QString title, QString prompt, qint64 firstAtUtcMs, qint64 intervalMs);
    void calendarRequested(QString id, QString title, QString prompt, loom_ai::ports::ReminderCalendarRule rule);
    void cancelRequested(QString id);
    void draftRequested(QString id, qint64 dueAtUtcMs);
private:
    void updateForm();
    void selectInbox();
    void selectSchedule();
    QGroupBox* form_;
    QLineEdit* title_;
    QPlainTextEdit* prompt_;
    ReminderScheduleEditor* schedule_;
    QLabel* status_;
    QPushButton* create_;
    QListWidget* schedules_;
    QPushButton* cancel_;
    QListWidget* inbox_;
    QPlainTextEdit* body_;
    QPushButton* draft_;
    QString requestId_;
    bool available_ = false;
};
}
