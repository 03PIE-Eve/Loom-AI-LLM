#pragma once
#include <loom_ai/workspace_files.hpp>
#include <QHash>
#include <QWidget>

class QLabel;
class QPushButton;
class QPlainTextEdit;
class QTreeWidget;
class QTreeWidgetItem;
namespace loom::ai::ui {
namespace files = loom_ai::ports;

struct WorkspaceFileDraft {
    QString workspace;
    files::WorkspaceRoot root;
    QString relative;
    QByteArray digest;
};

class WorkspaceBrowser final : public QWidget {
    Q_OBJECT
public:
    explicit WorkspaceBrowser(QWidget* parent);
    void setScope(const QString& workspace, const files::WorkspaceRoot& root, bool available);
    void showPanel();
    void directoryResult(const QString& request, const files::WorkspaceListing&, const QString& error);
    void previewResult(const QString& request, const files::WorkspaceText&, const QString& error);
    const QString& workspace() const { return workspace_; }
    const files::WorkspaceRoot& root() const { return root_; }
Q_SIGNALS:
    void rootRequested(const QString& path);
    void listRequested(const QString& request, const QString& directory);
    void previewRequested(const QString& request, const QString& file);
    void attachRequested(const WorkspaceFileDraft& choice);
    void panelClosed();
private:
    void reset();
    void populate(QTreeWidgetItem* item);
    QString workspace_, previewId_, previewPath_;
    files::WorkspaceRoot root_;
    bool available_ = false;
    quint64 viewGeneration_ = 0;
    QByteArray digest_;
    QHash<QString, QTreeWidgetItem*> pending_;
    QTreeWidget* tree_;
    QLabel* location_;
    QLabel* status_;
    QPlainTextEdit* preview_;
    QPushButton* choose_;
    QPushButton* clear_;
    QPushButton* attach_;
};
}
