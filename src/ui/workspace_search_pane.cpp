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
namespace files = loom_ai::ports;

WorkspaceSearchPane::WorkspaceSearchPane(QWidget* parent) : QWidget(parent)
{
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    mode_ = new QComboBox(this);
    mode_->setObjectName("loomAiFileSearchMode");
    mode_->setAccessibleName(tr("文件查找方式"));
    column->addWidget(mode_);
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
    include_ = new QLineEdit(this);
    include_->setObjectName("loomAiFileSearchInclude");
    include_->setAccessibleName(tr("文件路径筛选"));
    include_->setPlaceholderText(tr("路径筛选，可选，如 *.{cpp,hpp}"));
    include_->setMaxLength(files::maxWorkspaceQueryPattern);
    column->addWidget(include_);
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
    connect(include_, &QLineEdit::returnPressed, this, &WorkspaceSearchPane::start);
    connect(input_, &QLineEdit::textChanged, this, [this] { invalidate(); });
    connect(include_, &QLineEdit::textChanged, this, [this] { invalidate(); });
    connect(mode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &WorkspaceSearchPane::updateMode);
    connect(scope_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { invalidate(); });
    connect(hits_, &QListWidget::currentRowChanged, this, [this](int row) { open_->setEnabled(row >= 0); });
    connect(hits_, &QListWidget::itemActivated, this, [this] { openMatch(); });
    connect(open_, &QPushButton::clicked, this, &WorkspaceSearchPane::openMatch);
    hide();
    mode_->hide();
    updateMode();
}

QString WorkspaceSearchPane::mode() const { return mode_->currentData().toString(); }

void WorkspaceSearchPane::setServicesForScope(bool literal, bool query)
{
    if (literalAvailable_ == literal && queryAvailable_ == query) return;
    const auto previous = mode();
    literalAvailable_ = literal;
    queryAvailable_ = query;
    {
        const QSignalBlocker guard(mode_);
        mode_->clear();
        if (literal) mode_->addItem(tr("字面查找"), "literal");
        if (query) {
            mode_->addItem(tr("路径通配"), "glob");
            mode_->addItem(tr("正文正则"), "regex");
        }
        const auto index = mode_->findData(previous);
        if (index >= 0) mode_->setCurrentIndex(index);
    }
    mode_->setVisible(query);
    setVisible(literal || query);
    if (mode() != previous) updateMode();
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
    const QSignalBlocker input(input_), include(include_), scope(scope_);
    input_->clear();
    include_->clear();
    scope_->setCurrentIndex(0);
    selectDirectory({});
    invalidate();
}
void WorkspaceSearchPane::updateMode()
{
    const auto current = mode();
    const QSignalBlocker input(input_);
    const bool regex = current == "regex";
    include_->setVisible(regex);
    const int limit = current == "literal" ? 160 : files::maxWorkspaceQueryPattern;
    if (input_->text().size() > limit) input_->clear();
    input_->setMaxLength(limit);
    input_->setPlaceholderText(regex ? tr("输入正文正则表达式") : current == "glob" ? tr("输入路径通配，如 **/*.md") : tr("查找文件内容"));
    invalidate();
}
void WorkspaceSearchPane::invalidate()
{
    request_.clear(); query_.clear(); searchedDirectory_.clear(); requestedMode_.clear(); matches_.clear();
    hits_->clear(); hits_->hide(); open_->hide(); status_->clear(); status_->hide();
    const bool directoryReady = scope_->currentIndex() == 0 || !directory_.isEmpty();
    const bool enabled = literalAvailable_ || queryAvailable_;
    const auto pattern = input_->text();
    const bool hasPattern = mode() == "regex" ? !pattern.isEmpty() : !pattern.trimmed().isEmpty();
    find_->setEnabled(enabled && directoryReady && hasPattern);
    if (enabled && !directoryReady) {
        status_->setText(tr("请先在树中选择子目录，或选择整个工作区目录"));
        status_->show();
    }
    emit invalidated();
}
void WorkspaceSearchPane::start()
{
    if (!find_->isEnabled() || !isVisible()) return;
    invalidate();
    query_ = input_->text();
    request_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    status_->setText(tr("正在查找…"));
    status_->show();
    searchedDirectory_ = scope_->currentIndex() == 1 ? directory_ : QString{};
    requestedMode_ = mode();
    if (requestedMode_ == "literal") emit requested(request_, searchedDirectory_, query_);
    else {
        const bool regex = requestedMode_ == "regex";
        emit queryRequested(request_, searchedDirectory_, {regex ? files::WorkspaceQueryKind::Regex : files::WorkspaceQueryKind::Glob,
            query_, regex ? include_->text() : QString{}});
    }
}
bool WorkspaceSearchPane::inRange(const QString& path) const
{
    if (path.contains('\\') || path.contains(':') || path.contains(QChar::Null)) return false;
    for (const auto& part : path.split('/'))
        if (part.isEmpty() || part == "." || part == "..") return false;
    return searchedDirectory_.isEmpty() || path.startsWith(searchedDirectory_ + '/');
}
bool WorkspaceSearchPane::beginDelivery(const QString& id, const QString& error)
{
    if (!isVisible() || id.isEmpty() || id != request_ || requestedMode_ != mode()) return false;
    request_.clear();
    if (error.isEmpty()) return true;
    status_->setText(error);
    return false;
}
void WorkspaceSearchPane::deliver(const QString& id, const files::WorkspaceMatches& result, const QString& error)
{
    if (requestedMode_ != "literal" || !beginDelivery(id, error)) return;
    QVector<Hit> hits;
    for (const auto& hit : result.matches) {
        if (!inRange(hit.relativeFile)) { status_->setText(tr("搜索返回了范围外的路径，请重新搜索")); return; }
        hits.append(hit);
    }
    present(std::move(hits), result.skippedFiles, result.truncated);
}
void WorkspaceSearchPane::deliverQuery(const QString& id, const files::WorkspaceQueryResult& result, const QString& error)
{
    if (requestedMode_ == "literal" || !beginDelivery(id, error)) return;
    const bool glob = requestedMode_ == "glob";
    if ((glob && !result.matches.isEmpty()) || (!glob && !result.paths.isEmpty()) ||
        result.paths.size() > files::maxWorkspaceQueryMatches || result.matches.size() > files::maxWorkspaceQueryMatches) {
        status_->setText(tr("查找服务返回了错误的结果类型"));
        return;
    }
    QVector<Hit> hits;
    for (const auto& path : result.paths) {
        if (!inRange(path.relativeFile)) { status_->setText(tr("搜索返回了范围外的路径，请重新搜索")); return; }
        hits.append(path);
    }
    for (const auto& hit : result.matches) {
        if (!inRange(hit.match.relativeFile)) { status_->setText(tr("搜索返回了范围外的路径，请重新搜索")); return; }
        hits.append(hit);
    }
    present(std::move(hits), result.skippedFiles, result.truncated);
}
void WorkspaceSearchPane::present(QVector<Hit> hits, int skipped, bool truncated)
{
    matches_ = std::move(hits);
    auto describe = [this](const files::WorkspaceMatch& hit) {
        return tr("%1 · 第 %2 行  %3").arg(hit.relativeFile).arg(hit.line).arg(hit.excerpt);
    };
    for (const auto& hit : matches_) {
        if (const auto* path = std::get_if<files::WorkspacePathMatch>(&hit)) hits_->addItem(path->relativeFile);
        else if (const auto* regex = std::get_if<files::WorkspaceRegexMatch>(&hit)) hits_->addItem(describe(regex->match));
        else hits_->addItem(describe(std::get<files::WorkspaceMatch>(hit)));
    }
    const bool glob = requestedMode_ == "glob";
    QString message = (glob ? tr("%1 个文件") : tr("%1 处匹配")).arg(matches_.size());
    if (skipped > 0) message += tr(" · 略过 %1 个文件").arg(skipped);
    if (truncated) message += tr(" · 查找未完整覆盖，部分结果可能未显示");
    status_->setText(message);
    open_->setText(glob ? tr("打开文件") : tr("打开匹配行"));
    hits_->setVisible(!matches_.isEmpty());
    open_->setVisible(!matches_.isEmpty());
    if (!matches_.isEmpty()) hits_->setCurrentRow(0);
}
void WorkspaceSearchPane::openMatch()
{
    const auto row = hits_->currentRow();
    if (!isVisible() || row < 0 || row >= matches_.size()) return;
    const auto& hit = matches_[row];
    if (const auto* path = std::get_if<files::WorkspacePathMatch>(&hit)) emit pathOpened(path->relativeFile);
    else if (const auto* regex = std::get_if<files::WorkspaceRegexMatch>(&hit)) emit regexMatchOpened(*regex);
    else emit matchOpened(std::get<files::WorkspaceMatch>(hit), query_);
}
}
