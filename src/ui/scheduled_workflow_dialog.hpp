#pragma once

#include <loom_ai/reminder_calendar.hpp>
#include <QDialog>
#include <QString>
#include <QVector>
#include <optional>

class QDateTimeEdit;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace loom::ai::ui {

class ReminderScheduleEditor;

struct ScheduledWorkflowRow {
    QString id, materialName, model, status;
    qint64 dueAtUtcMs = 0;
    bool canCancel = false;
    std::optional<loom_ai::ports::ReminderCalendarRule> rule;
    int approvedRuns = 1, admittedRuns = 0;
};

struct ScheduledWorkflowDraft {
    QString path, prompt;
    qint64 dueAtUtcMs = 0, expiresAtUtcMs = 0;
    QString requestId;
    std::optional<loom_ai::ports::ReminderCalendarRule> rule;
    int maxRuns = 1;
};

struct ScheduledWorkflowReview {
    QString id, materialName, prompt, model, endpoint, sha256, preview;
    qint64 dueAtUtcMs = 0, expiresAtUtcMs = 0;
    QString requestId;
    std::optional<loom_ai::ports::ReminderCalendarRule> rule;
    int maxRuns = 1;
};

class ScheduledWorkflowDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ScheduledWorkflowDialog(const QString& conversation, QWidget* parent);
    const QString& conversation() const { return conversation_; }
    void setRows(const QVector<ScheduledWorkflowRow>& rows);
    void setCreationAvailable(bool once, bool recurring);
    bool isRecurring() const;
    void invalidateReview();
    bool completeReview(const QString& requestId);
    void showError(const QString& text);

Q_SIGNALS:
    void reviewRequested(const ScheduledWorkflowDraft& draft);
    void cancelRequested(const QString& id);

private:
    void updateActions();

    const QString conversation_;
    QString reviewRequest_;
    QGroupBox* form_ = nullptr;
    QLineEdit* material_ = nullptr;
    QPlainTextEdit* prompt_ = nullptr;
    ReminderScheduleEditor* schedule_ = nullptr;
    QSpinBox* maxRuns_ = nullptr;
    QDateTimeEdit* expires_ = nullptr;
    QPushButton* review_ = nullptr;
    QListWidget* rows_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QLabel* status_ = nullptr;
};

} // namespace loom::ai::ui
