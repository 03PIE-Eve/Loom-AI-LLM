#include "workspace_browser.hpp"
#include <QCryptographicHash>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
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
    auto* split = new QSplitter(Qt::Vertical, this);
    tree_ = new QTreeWidget(split);
    tree_->setObjectName("loomAiFileTree");
    tree_->setHeaderLabel(tr("工作区文件"));
    tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    preview_ = new QPlainTextEdit(split);
    preview_->setObjectName("loomAiFilePreview");
    preview_->setReadOnly(true);
    preview_->setPlaceholderText(tr("选择文本文件预览"));
    layout->addWidget(split, 1);
    status_ = new QLabel(this);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    attach_ = new QPushButton(tr("加入本轮资料"), this);
    attach_->setObjectName("loomAiAttachWorkspaceFile");
    layout->addWidget(attach_);
    connect(close, &QPushButton::clicked, this, [this] { hide(); reset(); emit panelClosed(); });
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
        digest_.clear(); preview_->clear(); attach_->setEnabled(false); previewId_.clear();
        if (!item || item->data(0, Qt::UserRole + 1).toBool()) return;
        previewPath_ = item->data(0, Qt::UserRole).toString();
        previewId_ = requestId();
        status_->setText(tr("正在读取…"));
        emit previewRequested(previewId_, previewPath_);
    });
    connect(attach_, &QPushButton::clicked, this, [this] {
        if (!digest_.isEmpty() && available_) emit attachRequested({workspace_, root_, previewPath_, digest_});
    });
    hide();
    reset();
}

void WorkspaceBrowser::setScope(const QString& workspace, const files::WorkspaceRoot& root, bool available)
{
    if (workspace_ == workspace && root_.path == root.path && root_.identity == root.identity && available_ == available) return;
    workspace_ = workspace;
    root_ = root;
    available_ = available;
    if (workspace_.isEmpty()) hide();
    reset();
}

void WorkspaceBrowser::showPanel()
{
    if (workspace_.isEmpty() || !isHidden()) return;
    show();
    reset();
}

void WorkspaceBrowser::reset()
{
    ++viewGeneration_;
    pending_.clear(); previewId_.clear(); previewPath_.clear(); digest_.clear();
    tree_->clear(); preview_->clear(); attach_->setEnabled(false);
    choose_->setEnabled(available_ && !workspace_.isEmpty());
    clear_->setEnabled(!root_.identity.isEmpty());
    location_->setText(root_.path);
    status_->setText(available_ ? QString{} : tr("启用工作区文件插件后可浏览"));
    if (isHidden() || !available_ || root_.identity.isEmpty()) return;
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
    if (!error.isEmpty()) { status_->setText(error); return; }
    if (text.utf8.size() > 4*1024*1024 || QCryptographicHash::hash(text.utf8, QCryptographicHash::Sha256).toHex() != text.sha256) {
        status_->setText(tr("无法核验文件内容")); return;
    }
    preview_->setPlainText(QString::fromUtf8(text.utf8));
    digest_ = text.sha256;
    attach_->setEnabled(true);
    status_->setText(tr("%1 · %2 字节").arg(previewPath_).arg(text.utf8.size()));
}
}
