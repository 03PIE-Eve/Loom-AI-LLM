#pragma once
#include "workspace_search_pane.hpp"
#include "workspace_media_pane.hpp"
#include <loom_ai/workspace_browser.hpp>
#include <loom_ai/workspace_files.hpp>
#include <QHash>
#include <QWidget>
#include <optional>

class QLabel;
class QStackedWidget;
class QCheckBox;
class QPushButton;
class QPlainTextEdit;
class QTreeWidget;
class QTreeWidgetItem;
namespace loom::ai::ui {
namespace files = loom_ai::ports;

class LocalMarkdownBrowser;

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
    ~WorkspaceBrowser() override;
    void setScope(const QString& workspace, const files::WorkspaceRoot& root, bool available);
    void showPanel();
    WorkspaceSearchPane* searchPane() const { return search_; }
    void setSearchAvailable(bool literal, bool query);
    WorkspaceMediaPane* mediaPane() const { return media_; }
    void setMediaAvailable(bool available);
    void directoryResult(const QString& request, const files::WorkspaceListing&, const QString& error);
    void previewResult(const QString& request, const files::WorkspaceText&, const QString& error);
    const QString& workspace() const { return workspace_; }
    const files::WorkspaceRoot& root() const { return root_; }
    QString selectedDirectory() const;
    struct SearchPreview {
        files::WorkspaceBrowserTarget target;
        QString literalQuery;
    };
    std::optional<SearchPreview> searchPreview() const;
    void openMatch(const files::WorkspaceMatch& match, const QString& query);
    void openPathMatch(const QString& path);
    void openRegexMatch(const files::WorkspaceRegexMatch& result);
Q_SIGNALS:
    void rootRequested(const QString& path);
    void listRequested(const QString& request, const QString& directory);
    void previewRequested(const QString& request, const QString& file, const QByteArray& expectedDigest);
    void previewCancelled();
    void attachRequested(const WorkspaceFileDraft& choice);
    void panelClosed();
    void directorySelectionChanged();
protected:
    void hideEvent(QHideEvent*) override;
    void showEvent(QShowEvent*) override;
private:
    void reset();
    void clearPreview();
    struct MatchColumns { int start, length; };
    void openPreview(QString path, QByteArray digest = {}, qint64 line = 0, QString query = {},
                     std::optional<MatchColumns> columns = {});
    bool selectMatch(const QString& source);
    void updateSearchAvailability();
    void populate(QTreeWidgetItem* item);
    QString workspace_, previewId_, previewPath_, markdownSource_;
    files::WorkspaceRoot root_;
    bool available_ = false, searchAvailable_ = false, queryAvailable_ = false, mediaAvailable_ = false;
    bool openedPathHit_ = false;
    QStackedWidget* previews_;
    WorkspaceMediaPane* media_;
    LocalMarkdownBrowser* markdown_;
    QCheckBox* formatted_;
    QString matchQuery_;
    QByteArray matchDigest_;
    qint64 matchLine_ = 0;
    std::optional<MatchColumns> matchColumns_;
    quint64 viewGeneration_ = 0;
    QByteArray digest_;
    QHash<QString, QTreeWidgetItem*> pending_;
    WorkspaceSearchPane* search_ = nullptr;
    QTreeWidget* tree_;
    QLabel* location_;
    QLabel* status_;
    QPlainTextEdit* preview_;
    QPushButton* choose_;
    QPushButton* clear_;
    QPushButton* attach_;
};
}
