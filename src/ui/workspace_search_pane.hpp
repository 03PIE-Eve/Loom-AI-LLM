#pragma once
#include <loom_ai/workspace_search.hpp>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace loom::ai::ui {
class WorkspaceSearchPane final : public QWidget {
    Q_OBJECT
public:
    explicit WorkspaceSearchPane(QWidget* parent);
    void setEnabledForScope(bool enabled);
    void selectDirectory(const QString& directory);
    void reset();
    void deliver(const QString& id, const loom_ai::ports::WorkspaceMatches&, const QString& error);
Q_SIGNALS:
    void requested(const QString& id, const QString& relativeDirectory, const QString& query);
    void invalidated();
    void matchOpened(const loom_ai::ports::WorkspaceMatch& match, const QString& query);
private:
    void invalidate();
    void start();
    void openMatch();
    QLineEdit* input_;
    QComboBox* scope_;
    QPushButton* find_;
    QListWidget* hits_;
    QPushButton* open_;
    QLabel* status_;
    bool enabled_ = false;
    QString directory_, searchedDirectory_, request_, query_;
    QVector<loom_ai::ports::WorkspaceMatch> matches_;
};
}
