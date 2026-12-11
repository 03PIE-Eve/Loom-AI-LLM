#include "workbench_view.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QPointer>
#include <QThread>

namespace loom::ai::ui {

void WorkbenchView::attachWorkspaceBrowser(files::WorkspaceBrowserPort& source, plugin_runtime::CancellationToken lifetime)
{
    const bool wasOpen = contributedBrowser_ ? !contributedBrowser_->widget().isHidden() : !fileBrowser_->isHidden();
    const auto scopeRevision = fileScope_.revision;
    const auto conversation = activeId_;
    // The real Files panel can mount after a saved result already started a fallback preview.
    const auto& legacyRoot = fileBrowser_->root();
    const auto preview = !contributedBrowser_ && wasOpen && fileScope_.available &&
        fileBrowser_->workspace() == fileScope_.workspaceId && legacyRoot.path == fileScope_.root.path &&
        legacyRoot.identity == fileScope_.root.identity ? fileBrowser_->searchPreview() : std::nullopt;
    detachWorkspaceBrowser();
    if (lifetime.isCancellationRequested()) return;
    const auto epoch = browserEpoch_;
    const auto current = [view = QPointer<WorkbenchView>(this), epoch, lifetime](quint64 revision) {
        return view && view->thread() == QThread::currentThread() && !lifetime.isCancellationRequested() &&
            view->browserEpoch_ == epoch && view->contributedBrowser_ && view->fileScope_.revision == revision &&
            view->contributedBrowser_->widget().isVisible() ? view.data() : nullptr;
    };
    auto browser = source.create({
        [current](quint64 revision, QString path) {
            if (auto* view = current(revision); view && (view->fileScope_.available || path.isEmpty()))
                emit view->workspaceRootRequested(view->fileScope_.workspaceId, path);
        },
        [current](quint64 revision, QString directory) {
            if (auto* view = current(revision); view && view->fileScope_.available) {
                view->contributedDirectory_ = std::move(directory);
                view->updateControls();
            }
        },
        [current](quint64 revision, QString path, QByteArray digest) {
            if (auto* view = current(revision); view && view->fileScope_.available && !path.isEmpty() && digest.size() == 64)
                view->selectWorkspaceAttachment({view->fileScope_.workspaceId, view->fileScope_.root, std::move(path), std::move(digest)});
        }
    });
    if (!browser || lifetime.isCancellationRequested()) return;
    auto* widget = &browser->widget();
    if (widget->parent() || widget->thread() != thread() || widget->testAttribute(Qt::WA_DeleteOnClose)) return;

    fileBrowser_->hide();
    fileBrowser_->setScope({}, {}, false);
    widget->hide();
    pageLayout_->insertWidget(pageLayout_->indexOf(fileBrowser_) + 1, widget, 1);
    contributedBrowserLifetime_ = std::move(lifetime);
    contributedBrowser_ = std::move(browser);
    widget->installEventFilter(this);
    contributedBrowser_->setScope(fileScope_);
    if (wasOpen) {
        showFiles();
        if (preview && contributedBrowser_ && !contributedBrowserLifetime_.isCancellationRequested() &&
            fileScope_.available && fileScope_.revision == scopeRevision && activeId_ == conversation)
            contributedBrowser_->open(preview->target, preview->literalQuery);
    }
    updateControls();
}

void WorkbenchView::removeWorkspaceBrowser()
{
    ++browserEpoch_;
    contributedDirectory_.clear();
    auto browser = std::move(contributedBrowser_);
    if (!browser) return;
    auto& widget = browser->widget();
    widget.removeEventFilter(this);
    widget.hide();
    pageLayout_->removeWidget(&widget);
    widget.setParent(nullptr);
}

void WorkbenchView::detachWorkspaceBrowser()
{
    const bool hadBrowser = static_cast<bool>(contributedBrowser_);
    const bool wasOpen = hadBrowser && !contributedBrowser_->widget().isHidden();
    removeWorkspaceBrowser();
    if (hadBrowser) emit workspaceBrowserSelectionInvalidated();
    fileBrowser_->setScope(fileScope_.workspaceId, fileScope_.root, fileScope_.available);
    if (wasOpen) fileBrowser_->showPanel();
    updateControls();
}

void WorkbenchView::showFiles()
{
    if (!contributedBrowser_) fileBrowser_->showPanel();
    else if (!fileScope_.workspaceId.isEmpty() && !contributedBrowserLifetime_.isCancellationRequested())
        contributedBrowser_->widget().show();
}

void WorkbenchView::hideFiles()
{
    if (contributedBrowser_) contributedBrowser_->widget().hide();
    else fileBrowser_->hide();
}

void WorkbenchView::invalidateWorkspaceBrowserSelection()
{
    if (!contributedBrowser_) return;
    ++fileScope_.revision;
    contributedDirectory_.clear();
    if (!contributedBrowserLifetime_.isCancellationRequested()) contributedBrowser_->setScope(fileScope_);
    emit workspaceBrowserSelectionInvalidated();
}

bool WorkbenchView::eventFilter(QObject* object, QEvent* event)
{
    if (event->type() == QEvent::Hide && contributedBrowser_ && object == &contributedBrowser_->widget()) {
        invalidateWorkspaceBrowserSelection();
        updateControls();
    }
    return QWidget::eventFilter(object, event);
}

void WorkbenchView::openFileHit(const WorkspaceSearchHit& hit, const QString& literalQuery)
{
    reviewPane_->hide();
    if (contributedBrowser_) {
        if (contributedBrowserLifetime_.isCancellationRequested()) return;
        showFiles();
        contributedBrowser_->open(hit, literalQuery);
    } else if (const auto* path = std::get_if<files::WorkspacePathMatch>(&hit))
        fileBrowser_->openPathMatch(path->relativeFile);
    else if (const auto* regex = std::get_if<files::WorkspaceRegexMatch>(&hit))
        fileBrowser_->openRegexMatch(*regex);
    else fileBrowser_->openMatch(std::get<files::WorkspaceMatch>(hit), literalQuery);
}

void WorkbenchView::selectWorkspaceAttachment(const WorkspaceFileDraft& file)
{
    if (delegatedReviewPage_) return;
    const auto origin = activeId_;
    clearComposerAttachment(origin);
    drafts_[origin].file = file;
    updateControls();
}

QString WorkbenchView::selectedFileDirectory(const files::WorkspaceSearchScope& search) const
{
    if (search.workspaceId != fileScope_.workspaceId || search.root.path != fileScope_.root.path ||
        search.root.identity != fileScope_.root.identity) return {};
    if (!contributedBrowser_) return fileBrowser_->selectedDirectory();
    return contributedBrowserLifetime_.isCancellationRequested() || !contributedBrowser_->widget().isVisible()
        ? QString{} : contributedDirectory_;
}

files::WorkspaceSearchScope WorkbenchView::goalWorkspaceSearchScope() const
{
    auto scope = workspaceSearchRoot_;
    scope.relativeDirectory = selectedFileDirectory(scope);
    return scope;
}
} // namespace loom::ai::ui
