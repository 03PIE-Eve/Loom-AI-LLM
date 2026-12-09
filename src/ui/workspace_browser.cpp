#include "workspace_browser.hpp"
#include "local_markdown_browser.hpp"
#include <QCheckBox>
#include <QFileInfo>
#include <QStackedWidget>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QHideEvent>
#include <QShowEvent>
#include <QTextCursor>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>

namespace loom::ai::ui {
namespace {
QString requestId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
}
WorkspaceBrowser::WorkspaceBrowser(QWidget* parent) : QWidget(parent)
{
    setObjectName("loomAiFilePanel");
    setMinimumWidth(230);
    auto* layout = new QVBoxLayout(this);
    auto* actions = new QHBoxLayout;
    choose_ = new QPushButton(tr("选择目录…"), this);
    choose_->setObjectName("loomAiChooseWorkspaceRoot");
    clear_ = new QPushButton(tr("清除关联"), this);
    clear_->setObjectName("loomAiClearWorkspaceRoot");
    auto* close = new QPushButton(tr("关闭"), this);
    actions->addWidget(choose_);
    actions->addWidget(clear_);
    actions->addWidget(close);
    layout->addLayout(actions);
    location_ = new QLabel(this);
    location_->setTextFormat(Qt::PlainText);
    location_->setWordWrap(true);
    layout->addWidget(location_);
    search_ = new WorkspaceSearchPane(this);
    layout->addWidget(search_);
    auto* split = new QSplitter(Qt::Vertical, this);
    tree_ = new QTreeWidget(split);
    tree_->setObjectName("loomAiFileTree");
    tree_->setHeaderLabel(tr("工作区文件"));
    tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    previews_ = new QStackedWidget(split);
    preview_ = new QPlainTextEdit(previews_);
    previews_->addWidget(preview_);
    markdown_ = new LocalMarkdownBrowser(previews_);
    markdown_->setObjectName("loomAiMarkdownPreview");
    previews_->addWidget(markdown_);
    media_ = new WorkspaceMediaPane(previews_);
    previews_->addWidget(media_);
    preview_->setObjectName("loomAiFilePreview");
    preview_->setReadOnly(true);
    preview_->setPlaceholderText(tr("选择文本文件预览"));
    layout->addWidget(split, 1);
    formatted_ = new QCheckBox(tr("格式化 Markdown"), this);
    formatted_->setObjectName("loomAiMarkdownFormatted");
    layout->addWidget(formatted_);
    connect(formatted_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled && !digest_.isEmpty()) {
            markdown_->showMarkdown(markdownSource_);
            previews_->setCurrentWidget(markdown_);
        } else {
            previews_->setCurrentWidget(preview_);
            markdown_->clear();
        }
    });
    status_ = new QLabel(this);
    status_->setObjectName("loomAiFileStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    connect(media_, &WorkspaceMediaPane::feedback, status_, &QLabel::setText);
    attach_ = new QPushButton(tr("加入本轮资料"), this);
    attach_->setObjectName("loomAiAttachWorkspaceFile");
    layout->addWidget(attach_);
    connect(close, &QPushButton::clicked, this, &QWidget::hide);
    connect(this, &WorkspaceBrowser::rootRequested, this, [this] {
        clearPreview();
        ++viewGeneration_;
        pending_.clear();
        tree_->clear();
        search_->reset();
    });
    connect(search_, &WorkspaceSearchPane::invalidated, this, [this] {
        if (!matchDigest_.isEmpty() || openedPathHit_) clearPreview();
    });
    connect(search_, &WorkspaceSearchPane::matchOpened, this, &WorkspaceBrowser::openMatch);
    connect(search_, &WorkspaceSearchPane::regexMatchOpened, this, &WorkspaceBrowser::openRegexMatch);
    connect(search_, &WorkspaceSearchPane::pathOpened, this, &WorkspaceBrowser::openPathMatch);
    connect(clear_, &QPushButton::clicked, this, [this] { emit rootRequested({}); });
    connect(choose_, &QPushButton::clicked, this, [this] {
        auto* chooser = new QFileDialog(this, tr("为当前工作区选择文件目录"), root_.path);
        chooser->setObjectName("loomAiWorkspaceRootDialog");
        chooser->setFileMode(QFileDialog::Directory);
        chooser->setOption(QFileDialog::ShowDirsOnly);
        chooser->setAttribute(Qt::WA_DeleteOnClose);
        const auto generation = viewGeneration_;
        connect(chooser, &QFileDialog::fileSelected, this, [this, generation](const QString& path) {
            if (generation == viewGeneration_ && !isHidden() && available_ && !path.isEmpty()) emit rootRequested(path);
        });
        chooser->open();
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, &WorkspaceBrowser::populate);
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        const auto path = item ? item->data(0, Qt::UserRole).toString() : QString{};
        const bool directory = item && item->data(0, Qt::UserRole + 1).toBool();
        search_->selectDirectory(selectedDirectory());
        emit directorySelectionChanged();
        if (item && !directory) openPreview(path);
        else clearPreview();
    });
    connect(attach_, &QPushButton::clicked, this, [this] {
        if (!digest_.isEmpty() && available_) emit attachRequested({workspace_, root_, previewPath_, digest_});
    });
    hide();
    reset();
}

QString WorkspaceBrowser::selectedDirectory() const
{
    const auto* item = tree_->currentItem();
    if (!item) return {};
    const auto path = item->data(0, Qt::UserRole).toString();
    return item->data(0, Qt::UserRole + 1).toBool() ? path : path.left(qMax(0, path.lastIndexOf('/')));
}

std::optional<WorkspaceBrowser::SearchPreview> WorkspaceBrowser::searchPreview() const
{
    if (!isVisible() || !available_ || workspace_.isEmpty() || root_.identity.isEmpty() || previewPath_.isEmpty()) return {};
    if (openedPathHit_) return SearchPreview{files::WorkspacePathMatch{previewPath_}, {}};
    if (matchDigest_.size() != 64 || matchLine_ < 1) return {};
    const files::WorkspaceMatch match{previewPath_, matchLine_, {}, matchDigest_};
    if (matchColumns_)
        return SearchPreview{files::WorkspaceRegexMatch{match, matchColumns_->start, matchColumns_->length}, {}};
    if (matchQuery_.isEmpty()) return {};
    return SearchPreview{match, matchQuery_};
}

WorkspaceBrowser::~WorkspaceBrowser()
{
    disconnect(tree_, nullptr, this, nullptr);
}

void WorkspaceBrowser::openMatch(const files::WorkspaceMatch& match, const QString& query)
{
    if (match.sha256.size() != 64 || match.line < 1 || match.relativeFile.isEmpty() || query.isEmpty() || !available_) {
        clearPreview(); status_->setText(tr("匹配记录无效，请重新搜索")); return;
    }
    showPanel();
    openPreview(match.relativeFile, match.sha256, match.line, query);
}

void WorkspaceBrowser::openPathMatch(const QString& path)
{
    if (!available_ || root_.identity.isEmpty()) return;
    showPanel();
    openPreview(path);
    openedPathHit_ = true;
}

void WorkspaceBrowser::openRegexMatch(const files::WorkspaceRegexMatch& result)
{
    const auto& hit = result.match;
    if (hit.sha256.size() != 64 || hit.line < 1 || hit.relativeFile.isEmpty() || result.column < 0 || result.length < 0 || !available_) {
        clearPreview(); status_->setText(tr("匹配记录无效，请重新搜索")); return;
    }
    showPanel();
    openPreview(hit.relativeFile, hit.sha256, hit.line, {}, MatchColumns{result.column, result.length});
}

void WorkspaceBrowser::setScope(const QString& workspace, const files::WorkspaceRoot& root, bool available)
{
    if (workspace_ == workspace && root_.path == root.path && root_.identity == root.identity && available_ == available) return;
    workspace_ = workspace;
    root_ = root;
    available_ = available;
    if (workspace_.isEmpty()) hide();
    updateSearchAvailability();
    reset();
}

void WorkspaceBrowser::setSearchAvailable(bool literal, bool query)
{
    searchAvailable_ = literal;
    queryAvailable_ = query;
    updateSearchAvailability();
}

void WorkspaceBrowser::setMediaAvailable(bool available)
{
    if (mediaAvailable_ == available) return;
    mediaAvailable_ = available;
    if (previews_->currentWidget() == media_) {
        const auto type = workspaceMediaType(previewPath_);
        if (!type.isEmpty()) media_->open(previewPath_, type, available && available_);
    }
}

void WorkspaceBrowser::updateSearchAvailability()
{
    const bool ready = available_ && !workspace_.isEmpty() && !root_.identity.isEmpty();
    search_->setServicesForScope(ready && searchAvailable_, ready && queryAvailable_);
}

void WorkspaceBrowser::clearPreview()
{
    emit previewCancelled();
    previewId_.clear(); previewPath_.clear(); digest_.clear();
    markdownSource_.clear();
    formatted_->setChecked(false);
    formatted_->hide();
    media_->reset();
    previews_->setCurrentWidget(preview_);
    matchDigest_.clear(); matchLine_ = 0; matchQuery_.clear(); matchColumns_.reset(); openedPathHit_ = false;
    preview_->clear();
    status_->clear();
    attach_->setEnabled(false);
}

void WorkspaceBrowser::openPreview(QString path, QByteArray digest, qint64 line, QString query,
                                   std::optional<MatchColumns> columns)
{
    clearPreview();
    previewPath_ = std::move(path);
    matchDigest_ = std::move(digest);
    matchLine_ = line;
    matchQuery_ = std::move(query);
    matchColumns_ = columns;
    const auto type = workspaceMediaType(previewPath_);
    if (!matchLine_ && !type.isEmpty()) {
        previews_->setCurrentWidget(media_);
        media_->open(previewPath_, type, mediaAvailable_ && available_);
        return;
    }
    previewId_ = requestId();
    status_->setText(tr("正在读取…"));
    emit previewRequested(previewId_, previewPath_, matchDigest_);
}

bool WorkspaceBrowser::selectMatch(const QString& source)
{
    // Providers count LF-delimited source lines. Qt also displays lone CR and U+2029
    // as paragraph breaks, so derive document positions from normalized source offsets.
    int begin = 0;
    for (qint64 line = 1; line < matchLine_; ++line) {
        const auto lf = source.indexOf('\n', begin);
        if (lf < 0) return false;
        begin = lf + 1;
    }
    const int next = source.indexOf('\n', begin);
    const int end = next < 0 ? source.size() : next;
    auto line = QStringView(source).mid(begin, end - begin);
    if (line.endsWith('\r')) line.chop(1);
    const auto columns = matchColumns_ ? *matchColumns_ :
        MatchColumns{int(line.indexOf(matchQuery_, 0, Qt::CaseInsensitive)), matchQuery_.size()};
    if (columns.start < 0 || columns.start > line.size() || columns.length > line.size() - columns.start) return false;
    const auto boundary = [line](int offset) { return offset == 0 || offset == line.size() || !line.at(offset).isLowSurrogate(); };
    if (!boundary(columns.start) || !boundary(columns.start + columns.length)) return false;
    QTextCursor cursor(preview_->document());
    cursor.setPosition(begin + columns.start);
    cursor.setPosition(begin + columns.start + columns.length, QTextCursor::KeepAnchor);
    preview_->setTextCursor(cursor);
    preview_->centerCursor();
    return true;
}

void WorkspaceBrowser::showPanel()
{
    if (!workspace_.isEmpty()) show();
}

void WorkspaceBrowser::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    reset();
}

void WorkspaceBrowser::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    reset();
    emit panelClosed();
}

void WorkspaceBrowser::reset()
{
    ++viewGeneration_;
    pending_.clear();
    search_->reset();
    clearPreview();
    tree_->clear();
    choose_->setEnabled(available_ && !workspace_.isEmpty());
    clear_->setEnabled(!root_.identity.isEmpty());
    location_->setText(root_.path);
    status_->setText(available_ ? QString{} : tr("启用工作区文件插件后可浏览"));
    if (!isVisible() || !available_ || root_.identity.isEmpty()) return;
    auto* item = new QTreeWidgetItem(tree_, {tr("根目录")});
    item->setData(0, Qt::UserRole + 1, true);
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    item->setExpanded(true);
}

void WorkspaceBrowser::populate(QTreeWidgetItem* item)
{
    if (item->data(0, Qt::UserRole + 2).toBool() || !available_ || root_.identity.isEmpty()) return;
    item->setData(0, Qt::UserRole + 2, true);
    const auto request = requestId();
    pending_.insert(request, item);
    emit listRequested(request, item->data(0, Qt::UserRole).toString());
}

void WorkspaceBrowser::directoryResult(const QString& request, const files::WorkspaceListing& listing, const QString& error)
{
    auto* item = pending_.take(request);
    if (!item) return;
    if (!error.isEmpty()) {
        item->setData(0, Qt::UserRole + 2, false);
        status_->setText(error);
        return;
    }
    const auto base = item->data(0, Qt::UserRole).toString();
    for (const auto& entry : listing.entries) {
        auto* child = new QTreeWidgetItem(item, {entry.name});
        child->setData(0, Qt::UserRole, base.isEmpty() ? entry.name : base + "/" + entry.name);
        child->setData(0, Qt::UserRole + 1, entry.directory);
        if (entry.directory) child->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    }
    if (listing.truncated) status_->setText(tr("此目录的项目超过显示上限"));
    if (listing.entries.isEmpty()) item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
}

void WorkspaceBrowser::previewResult(const QString& request, const files::WorkspaceText& text, const QString& error)
{
    if (request != previewId_ || request.isEmpty()) return;
    const bool match = !matchDigest_.isEmpty();
    if (!error.isEmpty() || text.utf8.size() > 4 * 1024 * 1024 ||
        (match && text.sha256 != matchDigest_) ||
        QCryptographicHash::hash(text.utf8, QCryptographicHash::Sha256).toHex() != text.sha256) {
        clearPreview();
        const auto reason = error.isEmpty() ? tr("无法核验文件内容") : error;
        status_->setText(match ? tr("文件或匹配已变更，请重新搜索") : reason);
        return;
    }
    auto source = QString::fromUtf8(text.utf8);
    source.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    preview_->setPlainText(source);
    if (match && !selectMatch(source)) {
        clearPreview(); status_->setText(tr("未能定位匹配行，请重新搜索")); return;
    }
    digest_ = text.sha256;
    const auto suffix = QFileInfo(previewPath_).suffix().toLower();
    const bool markdown = suffix == "md" || suffix == "markdown";
    if (markdown) markdownSource_ = std::move(source);
    formatted_->setVisible(markdown);
    attach_->setEnabled(true);
    status_->setText(tr("%1 · %2 字节").arg(previewPath_).arg(text.utf8.size()));
}
}
