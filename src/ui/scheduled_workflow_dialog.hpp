#pragma once

#include <QDialog>
#include <QString>
#include <QVector>

class QDateTimeEdit;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

namespace loom::ai::ui {

struct ScheduledWorkflowRow {
    QString id, materialName, model, status;
    qint64 dueAtUtcMs = 0;
    bool canCancel = false;
};

struct ScheduledWorkflowDraft {
    QString path, prompt;
    qint64 dueAtUtcMs = 0, expiresAtUtcMs = 0;
    QString requestId;
};

struct ScheduledWorkflowReview {
    QString id, materialName, prompt, model, endpoint, sha256, preview;
    qint64 dueAtUtcMs = 0, expiresAtUtcMs = 0;
    QString requestId;
};

class ScheduledWorkflowDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ScheduledWorkflowDialog(const QString& conversation, QWidget* parent);
    const QString& conversation() const { return conversation_; }
    void setRows(const QVector<ScheduledWorkflowRow>& rows);
    void setCreationAvailable(bool available);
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
    QDateTimeEdit* due_ = nullptr;
    QDateTimeEdit* expires_ = nullptr;
    QPushButton* review_ = nullptr;
    QListWidget* rows_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QLabel* status_ = nullptr;
};

} // namespace loom::ai::ui
