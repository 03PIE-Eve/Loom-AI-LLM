#include "workspace_files_connection.hpp"
#include <QCryptographicHash>

namespace loom_ai {
namespace pr = plugin_runtime;
WorkspaceFilesConnection::WorkspaceFilesConnection(std::function<void()> changed, Persist persist, std::function<void(QString)> report)
    : changed_(std::move(changed)), persist_(std::move(persist)), report_(std::move(report)),
      scheduler_(std::make_shared<pr::qt::QtScheduler>(this)) {}

bool WorkspaceFilesConnection::available() const { return ref_ && !lifetime_.isCancellationRequested(); }

bool WorkspaceFilesConnection::matchesWorkspace(const QString& workspace, const ports::WorkspaceRoot& root) const
{
    return available() && !identifying_ && !workspace.isEmpty() && workspace == group_.id &&
        !root.identity.isEmpty() && root.identity == group_.rootIdentity && root.path == group_.rootPath;
}

void WorkspaceFilesConnection::cancelPanel()
{
    cancelRootSelection();
    previewStop_.requestCancel();
    panelStop_.requestCancel();
    panelStop_ = pr::CancellationSource{};
}

bool WorkspaceFilesConnection::cancelRootSelection()
{
    if (!identifying_) return false;
    ++rootRevision_;
    identifying_ = false;
    rootStop_.requestCancel();
    return true;
}

void WorkspaceFilesConnection::cancelReads()
{
    directoryScopeStop_.requestCancel();
    directoryScopeStop_ = pr::CancellationSource{};
    for (const auto& source : reads_) source.requestCancel();
}

void WorkspaceFilesConnection::detach()
{
    cancelPanel();
    cancelReads();
    ref_.reset();
    changed_();
}

void WorkspaceFilesConnection::attach(pr::ServiceRef<ports::WorkspaceFilesPort> ref, pr::CancellationToken lifetime)
{
    detach();
    ref_ = std::move(ref);
    lifetime_ = lifetime;
    changed_();
}

void WorkspaceFilesConnection::setWorkspace(const HistoryWorkspace& group)
{
    if (group_.id != group.id || group_.rootPath != group.rootPath || group_.rootIdentity != group.rootIdentity) {
        cancelPanel();
        cancelReads();
    }
    group_ = group;
}

void WorkspaceFilesConnection::call(pr::CancellationToken token, Invoke operation, std::function<void(QString)> done)
{
    if (!available() || token.isCancellationRequested()) { done(tr("工作区文件服务不可用")); return; }
    const auto lifetime = lifetime_;
    ++pending_;
    ref_->invoke(std::move(operation)).thenOn(scheduler_, [this, done = std::move(done), token, lifetime](const pr::Result<void>& result) {
        --pending_;
        if (lifetime.isCancellationRequested() || token.isCancellationRequested()) done(tr("工作区文件读取已取消"));
        else done(result.hasValue() ? QString{} : QString::fromStdString(result.error().message));
    });
}

void WorkspaceFilesConnection::requestRoot(const QString& workspace, const QString& path)
{
    if (workspace.isEmpty() || workspace != group_.id) return;
    const auto expected = group_;
    const auto revision = ++rootRevision_;
    rootStop_.requestCancel();
    rootStop_ = pr::CancellationSource{};
    cancelReads();
    identifying_ = !path.isEmpty();
    if (path.isEmpty()) { persist_(expected, {}); return; }
    const auto token = rootStop_.token();
    auto out = std::make_shared<ports::WorkspaceRoot>();
    call(token, [path, token, out](auto& port) { return port.identify(path, token, out); },
         [this, revision, expected, out](QString error) {
             if (revision != rootRevision_) return;
             identifying_ = false;
             if (error.isEmpty() && (out->path.isEmpty() || out->identity.isEmpty())) error = tr("目录身份无效");
             if (error.isEmpty()) persist_(expected, *out); else { report_(error); changed_(); }
         });
}

void WorkspaceFilesConnection::bind(Browser* panel)
{
    if (panel_) disconnect(panel_, nullptr, this, nullptr);
    cancelPanel();
    panel_ = panel;
    connect(panel, &QObject::destroyed, this, [this] { cancelPanel(); });
    connect(panel, &Browser::panelClosed, this, [this] { cancelPanel(); });
    connect(panel, &Browser::listRequested, this, [this](const QString& request, const QString& relative) {
        const auto token = panelStop_.token();
        auto out = std::make_shared<ports::WorkspaceListing>();
        call(token, [root = panel_->root(), relative, token, out](auto& port) { return port.list(root, relative, token, out); },
             [panel = panel_, token, request, out](QString error) {
                 if (panel && !token.isCancellationRequested()) panel->directoryResult(request, *out, error);
             });
    });
    connect(panel, &Browser::previewCancelled, this, [this] { previewStop_.requestCancel(); });
    connect(panel, &Browser::previewRequested, this, [this](const QString& request, const QString& relative, const QByteArray& expected) {
        previewStop_.requestCancel();
        previewStop_ = pr::CancellationSource{};
        const auto token = previewStop_.token();
        auto out = std::make_shared<ports::WorkspaceText>();
        call(token, [root = panel_->root(), relative, expected, token, out](auto& port) { return port.readText(root, relative, expected, token, out); },
             [panel = panel_, token, request, out](QString error) {
                 if (panel && !token.isCancellationRequested()) panel->previewResult(request, *out, error);
             });
    });
}

void WorkspaceFilesConnection::listDirectory(const QString& workspace, const ports::WorkspaceRoot& root, const QString& relative,
                                             pr::CancellationSource stop, Listed done)
{
    if (!matchesWorkspace(workspace, root)) {
        done(tr("所选目录的工作区或根目录已变更，请重新选择"), {});
        return;
    }
    auto out = std::make_shared<ports::WorkspaceListing>();
    const auto id = ++nextRead_;
    reads_.insert(id, stop);
    const auto token = stop.token();
    call(token, [root, relative, token, out](auto& port) { return port.list(root, relative, token, out); },
         [this, id, out, done = std::move(done)](QString error) {
             reads_.remove(id);
             const bool ok = error.isEmpty();
             done(std::move(error), ok ? std::move(*out) : ports::WorkspaceListing{});
         });
}

void WorkspaceFilesConnection::snapshot(const File& file, pr::CancellationSource stop, Read done)
{
    if (identifying_ || file.workspace.isEmpty() || file.workspace != group_.id || file.root.path != group_.rootPath ||
        file.root.identity.isEmpty() || file.root.identity != group_.rootIdentity || file.relative.isEmpty() || file.digest.isEmpty()) {
        done(tr("所选文件的工作区或目录已变更，请重新选择"), {}); return;
    }
    auto out = std::make_shared<ports::WorkspaceText>();
    const auto id = ++nextRead_;
    reads_.insert(id, stop);
    const auto token = stop.token();
    call(token, [file, token, out](auto& port) { return port.readText(file.root, file.relative, file.digest, token, out); },
         [this, id, out, file, done = std::move(done)](QString error) {
             reads_.remove(id);
             if (error.isEmpty() && (out->utf8.size() > 4 * 1024 * 1024 || out->sha256 != file.digest ||
                 QCryptographicHash::hash(out->utf8, QCryptographicHash::Sha256).toHex() != file.digest))
                 error = tr("所选文件内容已变更，请重新预览");
             done(error, error.isEmpty() ? *out : ports::WorkspaceText{});
         });
}
} // namespace loom_ai
