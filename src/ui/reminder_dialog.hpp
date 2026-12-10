#pragma once
#include "reminder_schedule_editor.hpp"
#include <loom_ai/reminder_management.hpp>
#include <QDateTime>
#include <QDialog>
#include <QHash>
#include <QPointer>
#include <functional>
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QGroupBox;

namespace loom::ai::ui {
struct ReminderMessage { QString id, title, prompt; qint64 dueAtUtcMs; };
class ReminderEditDialog;
class ReminderProposalDialog;

class ReminderDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ReminderDialog(QWidget* parent);
    void display(bool service, bool calendar, const QVector<loom_ai::ports::ReminderEntry>&,
                 const QHash<QString, CalendarLabel>& rules, const QVector<ReminderMessage>&,
                 const QHash<QString, loom_ai::ports::ReminderCalendarEntry>& editable = {});
    void status(const QString& text);
    void created();
    void edited();
    void editFailed(const QString& text);
    void setProposalDestination(const QString& model, const QString& endpoint);
    void setProposalAvailable(bool available);
    void setProposalPending(bool pending);
    void reviewProposal(const QString& action, const QString& exactDetails, std::function<void(bool)> decision);
Q_SIGNALS:
    void createRequested(QString id, QString title, QString prompt, qint64 firstAtUtcMs, qint64 intervalMs);
    void calendarRequested(QString id, QString title, QString prompt, loom_ai::ports::ReminderCalendarRule rule);
    void cancelRequested(QString id);
    void editRequested(loom_ai::ports::ReminderCalendarEntry expected, loom_ai::ports::ReminderEdit edit);
    void proposalRequested(const QString& input, const QDateTime& exactTime);
    void draftRequested(QString id, qint64 dueAtUtcMs);
private:
    void updateForm();
    void selectInbox();
    void selectSchedule();
    void openEditDialog();
    void openProposalDialog();
    void updateProposalControls();
    QGroupBox* form_;
    QLineEdit* title_;
    QPlainTextEdit* prompt_;
    ReminderScheduleEditor* schedule_;
    QLabel* status_;
    QPushButton* create_;
    QListWidget* schedules_;
    QPushButton* edit_;
    QPushButton* proposal_;
    QPushButton* cancel_;
    QListWidget* inbox_;
    QPlainTextEdit* body_;
    QPushButton* draft_;
    QString requestId_;
    QHash<QString, loom_ai::ports::ReminderCalendarEntry> editable_;
    QPointer<ReminderEditDialog> editing_;
    QPointer<ReminderProposalDialog> proposalComposer_;
    QPointer<QDialog> proposalReview_;
    QString proposalDraft_, proposalModel_, proposalEndpoint_;
    bool available_ = false, calendarAvailable_ = false;
    bool proposalAvailable_ = false, proposalPending_ = false;
};
}
