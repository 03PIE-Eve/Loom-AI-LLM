#pragma once
#include "history_store.hpp"
#include "workspace_browser.hpp"
#include <plugin_runtime/qt/scheduler.hpp>
#include <QPointer>
#include <functional>
#include <optional>

namespace loom_ai {
// UI-thread owner of one optional provider binding and the active panel's cancellable operations.
class WorkspaceFilesConnection final : public QObject {
public:
    using Browser = loom::ai::ui::WorkspaceBrowser;
    using File = loom::ai::ui::WorkspaceFileDraft;
    using Persist = std::function<void(HistoryWorkspace, ports::WorkspaceRoot)>;
    using Read = std::function<void(QString, ports::WorkspaceText)>;
    using Listed = std::function<void(QString, ports::WorkspaceListing)>;
    WorkspaceFilesConnection(std::function<void()> changed, Persist persist, std::function<void(QString)> report);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceFilesPort>, plugin_runtime::CancellationToken lifetime);
    void detach();
    void bind(Browser* panel);
    void setWorkspace(const HistoryWorkspace& group);
    void requestRoot(const QString& workspace, const QString& path);
    bool cancelRootSelection();
    void listDirectory(const QString& workspace, const ports::WorkspaceRoot&, const QString& relative,
                       plugin_runtime::CancellationSource stop, Listed);
    void snapshot(const File& file, plugin_runtime::CancellationSource stop, Read done);
    bool available() const;
    bool matchesWorkspace(const QString& workspace, const ports::WorkspaceRoot&) const;
    plugin_runtime::CancellationToken lifetime() const { return lifetime_; }
    plugin_runtime::CancellationToken directoryScopeLifetime() const { return directoryScopeStop_.token(); }
    bool changingRoot(const QString& workspace) const { return identifying_ && workspace == group_.id; }
    bool busy() const { return pending_ != 0; }
private:
    using Invoke = std::function<ports::Task(ports::WorkspaceFilesPort&)>;
    void call(plugin_runtime::CancellationToken token, Invoke operation, std::function<void(QString)> done);
    void cancelPanel();
    void cancelReads();
    QPointer<Browser> panel_;
    HistoryWorkspace group_;
    std::function<void()> changed_;
    Persist persist_;
    std::function<void(QString)> report_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::optional<plugin_runtime::ServiceRef<ports::WorkspaceFilesPort>> ref_;
    plugin_runtime::CancellationToken lifetime_;
    plugin_runtime::CancellationSource panelStop_, previewStop_, rootStop_, directoryScopeStop_;
    QHash<quint64, plugin_runtime::CancellationSource> reads_;
    quint64 nextRead_ = 0;
    bool identifying_ = false;
    quint64 rootRevision_ = 0;
    int pending_ = 0;
};
} // namespace loom_ai
