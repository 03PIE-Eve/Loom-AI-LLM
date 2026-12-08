#include "workspace_review_pane.hpp"
#include <QFontDatabase>
#include <QDateTime>
#include <QHideEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::ai::ui {
namespace {
QString fileLabel(const QJsonObject& file)
{
    const auto kind = file.value("kind").toString();
    const auto type = kind == "added" ? QObject::tr("新增") : kind == "removed" ? QObject::tr("删除") :
                      kind == "modified" ? QObject::tr("修改") : QObject::tr("无法判断");
    const auto delta = kind == "unavailable" ? QString{} :
        QObject::tr("  +%1 / −%2").arg(file.value("added").toInt()).arg(file.value("removed").toInt());
    return QObject::tr("%1  %2%3").arg(file.value("path").toString(), type, delta);
}
QString statusLine(const QJsonObject& info)
{
    const auto state = info.value("state").toString();
    if (state == "complete") return info.value("files").toArray().isEmpty() ? QObject::tr("本轮两次读取之间未发现文件变更。") :
        QObject::tr("本轮两次读取之间观察到的文件变更。");
    if (state == "partial") return QObject::tr("部分文件或目录未能比较。未列出的文件也可能有变更。");
    return QObject::tr("未取得完整的两次读取，无法判断本轮变更。");
}
}
QString workspaceReviewSummary(const QString& metadata)
{
    const auto info = QJsonDocument::fromJson(metadata.toUtf8()).object();
    const auto files = info.value("files").toArray();
    QStringList text{statusLine(info)};
    for (int i = 0; i < qMin(5, files.size()); ++i) text.append(fileLabel(files.at(i).toObject()));
    if (files.size() > 5) text.append(QObject::tr("还有 %1 个文件").arg(files.size() - 5));
    return text.join('\n');
}

WorkspaceReviewPane::WorkspaceReviewPane(QWidget* parent) : QWidget(parent)
{
    setObjectName("loomAiWorkspaceReview");
    auto* layout = new QVBoxLayout(this);
    auto* close = new QPushButton(tr("关闭文件变更审阅"), this);
    close->setObjectName("loomAiCloseWorkspaceReview");
    layout->addWidget(close);
    connect(close, &QPushButton::clicked, this, &QWidget::hide);
    status_ = new QLabel(this);
    status_->setObjectName("loomAiWorkspaceReviewStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    files_ = new QListWidget(this);
    files_->setObjectName("loomAiWorkspaceReviewFiles");
    files_->setAccessibleName(tr("本轮观察到的文件"));
    layout->addWidget(files_, 1);
    diff_ = new QPlainTextEdit(this);
    diff_->setObjectName("loomAiWorkspaceReviewDiff");
    diff_->setAccessibleName(tr("文件差异，只读"));
    diff_->setReadOnly(true);
    diff_->setLineWrapMode(QPlainTextEdit::NoWrap);
    diff_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(diff_, 3);
    connect(files_, &QListWidget::currentRowChanged, this, [this] { select(); });
    hide();
}

void WorkspaceReviewPane::present(const QString& metadata, std::shared_ptr<const ReviewReport> report)
{
    report_ = std::move(report);
    files_->clear();
    diff_->clear();
    const auto info = QJsonDocument::fromJson(metadata.toUtf8()).object();
    const auto files = info.value("files").toArray();
    QString status = statusLine(info);
    if (info.contains("startedAtUtcMs") && info.contains("endedAtUtcMs")) {
        const auto local = [&](const char* field) {
            return QDateTime::fromMSecsSinceEpoch(info.value(field).toVariant().toLongLong()).toString("yyyy-MM-dd HH:mm:ss");
        };
        status += tr("\n本地采集时间 %1 至 %2").arg(local("startedAtUtcMs"), local("endedAtUtcMs"));
    }
    if (!files.isEmpty() && !report_) status += tr(" 此处保留历史清单，差异正文已释放。");
    status_->setText(status);
    for (const auto& value : files) {
        const auto file = value.toObject();
        const auto path = file.value("path").toString();
        const auto kind = file.value("kind").toString();
        auto* row = new QListWidgetItem(fileLabel(file), files_);
        row->setData(Qt::UserRole, path);
        row->setData(Qt::UserRole + 1, kind);
    }
    if (files_->count()) files_->setCurrentRow(0);
    show();
}

void WorkspaceReviewPane::select()
{
    const auto* row = files_->currentItem();
    if (!row) { diff_->clear(); return; }
    if (row->data(Qt::UserRole + 1) == "unavailable") { diff_->setPlainText(tr("此文件未能比较。")); return; }
    if (!report_) { diff_->setPlainText(tr("此文件的差异正文已释放。")); return; }
    const auto path = row->data(Qt::UserRole).toString();
    const auto file = std::find_if(report_->changes.cbegin(), report_->changes.cend(),
        [&](const auto& change) { return change.relativeFile == path; });
    if (file == report_->changes.cend()) { diff_->clear(); return; }
    QStringList lines;
    int before = 0, after = 0;
    for (const auto& line : file->lines) {
        if ((line.before && line.before > before + 1) || (line.after && line.after > after + 1)) lines.append(QStringLiteral("…"));
        if (line.before) before = line.before;
        if (line.after) after = line.after;
        const auto prefix = !line.before ? QStringLiteral("+") : !line.after ? QStringLiteral("-") : QStringLiteral(" ");
        lines.append(QString("%1\t%2\t%3 %4").arg(line.before ? QString::number(line.before) : QString{},
            line.after ? QString::number(line.after) : QString{}, prefix, line.text));
    }
    if (file->previewTruncated) lines.append(tr("… 差异预览已截断"));
    if (lines.isEmpty()) lines.append(tr("本次比较没有可显示的差异行。"));
    diff_->setPlainText(lines.join('\n'));
}
void WorkspaceReviewPane::hideEvent(QHideEvent* event)
{
    report_.reset();
    files_->clear();
    diff_->clear();
    QWidget::hideEvent(event);
}
}
