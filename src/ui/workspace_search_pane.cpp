#include "workspace_search_pane.hpp"
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QUuid>
#include <QVBoxLayout>

namespace loom::ai::ui {
WorkspaceSearchPane::WorkspaceSearchPane(QWidget* parent) : QWidget(parent)
{
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    auto* command = new QHBoxLayout;
    input_ = new QLineEdit(this);
    input_->setObjectName("loomAiFileSearchQuery");
    input_->setPlaceholderText(tr("查找文件内容"));
    input_->setMaxLength(160);
    find_ = new QPushButton(tr("查找"), this);
    find_->setObjectName("loomAiRunFileSearch");
    command->addWidget(input_, 1);
    command->addWidget(find_);
    column->addLayout(command);
    scope_ = new QComboBox(this);
    scope_->setObjectName("loomAiFileSearchScope");
    scope_->setAccessibleName(tr("文件查找范围"));
    scope_->addItem(tr("整个工作区目录"));
    scope_->addItem(tr("树中选定的目录"));
    column->addWidget(scope_);
    status_ = new QLabel(this);
    status_->setObjectName("loomAiFileSearchStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    column->addWidget(status_);
    hits_ = new QListWidget(this);
    hits_->setObjectName("loomAiFileSearchHits");
    hits_->setAccessibleName(tr("文件内容匹配"));
    hits_->setMaximumHeight(115);
    column->addWidget(hits_);
    open_ = new QPushButton(tr("打开匹配行"), this);
    open_->setObjectName("loomAiOpenFileHit");
    column->addWidget(open_);
    connect(find_, &QPushButton::clicked, this, &WorkspaceSearchPane::start);
    connect(input_, &QLineEdit::returnPressed, this, &WorkspaceSearchPane::start);
    connect(input_, &QLineEdit::textChanged, this, [this] { invalidate(); });
    connect(scope_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { invalidate(); });
    connect(hits_, &QListWidget::currentRowChanged, this, [this](int row) { open_->setEnabled(row >= 0); });
    connect(hits_, &QListWidget::itemActivated, this, [this] { openMatch(); });
    connect(open_, &QPushButton::clicked, this, &WorkspaceSearchPane::openMatch);
    hide();
    invalidate();
}

void WorkspaceSearchPane::setEnabledForScope(bool enabled)
{
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    setVisible(enabled);
    reset();
}
void WorkspaceSearchPane::selectDirectory(const QString& directory)
{
    if (directory_ == directory) return;
    directory_ = directory;
    scope_->setItemText(1, directory.isEmpty() ? tr("树中选定的目录") : tr("选定目录 · %1").arg(directory));
    if (scope_->currentIndex() == 1) invalidate();
}
void WorkspaceSearchPane::reset()
{
    const QSignalBlocker input(input_), scope(scope_);
    input_->clear();
    scope_->setCurrentIndex(0);
    selectDirectory({});
    invalidate();
}
void WorkspaceSearchPane::invalidate()
{
    request_.clear(); query_.clear(); searchedDirectory_.clear(); matches_.clear();
    hits_->clear(); hits_->hide(); open_->hide(); status_->clear(); status_->hide();
    const bool directoryReady = scope_->currentIndex() == 0 || !directory_.isEmpty();
    find_->setEnabled(enabled_ && directoryReady && !input_->text().trimmed().isEmpty());
    if (enabled_ && !directoryReady) {
        status_->setText(tr("请先在树中选择子目录，或选择整个工作区目录"));
        status_->show();
    }
    emit invalidated();
}
void WorkspaceSearchPane::start()
{
    if (!enabled_ || !find_->isEnabled() || !isVisible()) return;
    invalidate();
    query_ = input_->text();
    request_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    status_->setText(tr("正在查找…"));
    status_->show();
    searchedDirectory_ = scope_->currentIndex() == 1 ? directory_ : QString{};
    emit requested(request_, searchedDirectory_, query_);
}
void WorkspaceSearchPane::deliver(const QString& id, const loom_ai::ports::WorkspaceMatches& result, const QString& error)
{
    if (!enabled_ || !isVisible() || id.isEmpty() || id != request_) return;
    request_.clear();
    if (!error.isEmpty()) { status_->setText(error); return; }
    for (const auto& hit : result.matches) {
        if (!searchedDirectory_.isEmpty() && !hit.relativeFile.startsWith(searchedDirectory_ + '/')) {
            status_->setText(tr("搜索返回了范围外的路径，请重新搜索"));
            matches_.clear();
            return;
        }
    }
    matches_ = result.matches;
    for (const auto& hit : matches_)
        hits_->addItem(tr("%1 · 第 %2 行  %3").arg(hit.relativeFile).arg(hit.line).arg(hit.excerpt));
    QString message = tr("%1 处匹配").arg(matches_.size());
    if (result.skippedFiles > 0) message += tr(" · 略过 %1 个文件").arg(result.skippedFiles);
    if (result.truncated) message += tr(" · 查找未完整覆盖，部分结果可能未显示");
    status_->setText(message);
    hits_->setVisible(!matches_.isEmpty());
    open_->setVisible(!matches_.isEmpty());
    if (!matches_.isEmpty()) hits_->setCurrentRow(0);
}
void WorkspaceSearchPane::openMatch()
{
    const auto row = hits_->currentRow();
    if (enabled_ && isVisible() && row >= 0 && row < matches_.size()) emit matchOpened(matches_[row], query_);
}
}
