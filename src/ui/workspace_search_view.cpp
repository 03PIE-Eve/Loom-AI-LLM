#include "workspace_search_view.hpp"
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>

namespace loom::ai::ui {
namespace {
using namespace loom_ai::ports;
constexpr int maxMetadataBytes = 16384;

bool digest(const QByteArray& value)
{
    return value.size() == 64 && std::all_of(value.cbegin(), value.cend(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool relativePath(const QString& value)
{
    if (value.isEmpty() || value.contains('\\') || value.contains(':') || value.contains(QChar::Null)) return false;
    const auto parts = value.split('/');
    return std::none_of(parts.cbegin(), parts.cend(), [](const QString& part) {
        return part.isEmpty() || part == "." || part == "..";
    });
}

std::optional<WorkspaceSearchRecord> decode(const QString& metadata)
{
    const auto bytes = metadata.toUtf8();
    if (bytes.size() > maxMetadataBytes) return {};
    const auto object = QJsonDocument::fromJson(bytes).object();
    if (object.value("version").toInt() != 1 || !object.value("hits").isArray()) return {};
    WorkspaceSearchRecord record{object.value("workspace").toString(), object.value("directory").toString(),
        object.value("query").toString(), object.value("scope_sha256").toString().toLatin1()};
    const auto hits = object.value("hits").toArray();
    if (record.workspaceId.isEmpty() || record.query.trimmed().isEmpty() || record.query.size() > 160 ||
        record.query.contains('\n') || record.query.contains('\r') || record.query.contains(QChar::Null) ||
        (!record.directory.isEmpty() && !relativePath(record.directory)) || !digest(record.scopeSha256) ||
        hits.size() > maxWorkspaceToolMatches) return {};
    for (const auto& value : hits) {
        const auto hit = value.toObject();
        WorkspaceMatch match{hit.value("file").toString(), hit.value("line").toInt(), {}, hit.value("sha256").toString().toLatin1()};
        if (!relativePath(match.relativeFile) || match.line < 1 || !digest(match.sha256) ||
            (!record.directory.isEmpty() && !match.relativeFile.startsWith(record.directory + '/'))) return {};
        record.matches.matches.append(std::move(match));
    }
    record.matches.truncated = object.value("truncated").toBool();
    record.matches.skippedFiles = object.value("skipped_files").toInt(0);
    return record;
}
}

QString workspaceSearchMetadata(const WorkspaceSearchScope& scope, const QString& query, const WorkspaceMatches& matches)
{
    QJsonArray hits;
    for (const auto& match : matches.matches)
        hits.append(QJsonObject{{"file", match.relativeFile}, {"line", double(match.line)},
                                {"sha256", QString::fromLatin1(match.sha256)}});
    const QJsonObject object{{"version", 1}, {"workspace", scope.workspaceId}, {"directory", scope.relativeDirectory},
        {"query", query}, {"scope_sha256", QString::fromLatin1(workspaceSearchScopeDigest(scope))}, {"hits", hits},
        {"truncated", matches.truncated}, {"skipped_files", matches.skippedFiles}};
    const auto data = QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
    return decode(data) ? data : QString{};
}

void showWorkspaceSearchRecord(QWidget* parent, const QString& metadata,
    std::function<void(const WorkspaceSearchRecord&, const WorkspaceMatch&)> open)
{
    const auto record = decode(metadata);
    if (!record) return;
    auto* dialog = new QDialog(parent);
    dialog->setObjectName("loomAiWorkspaceSearchResults");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QObject::tr("本轮工作区检索"));
    auto* layout = new QVBoxLayout(dialog);
    auto* description = new QLabel(QObject::tr("%1 · %2 处匹配").arg(record->query).arg(record->matches.matches.size()), dialog);
    description->setTextFormat(Qt::PlainText);
    if (record->matches.truncated) description->setText(description->text() + QObject::tr(" · 部分结果"));
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* hits = new QListWidget(dialog);
    hits->setObjectName("loomAiWorkspaceSearchResultRows");
    for (const auto& match : record->matches.matches)
        hits->addItem(QObject::tr("%1 · 第 %2 行").arg(match.relativeFile).arg(match.line));
    if (!record->matches.matches.isEmpty()) layout->addWidget(hits);
    auto* button = new QPushButton(QObject::tr("打开匹配行"), dialog);
    button->setObjectName("loomAiOpenWorkspaceSearchMatch");
    button->setVisible(!record->matches.matches.isEmpty());
    button->setEnabled(false);
    layout->addWidget(button);
    auto choose = [record, hits, dialog, open = std::move(open)] {
        const int row = hits->currentRow();
        if (row < 0 || row >= record->matches.matches.size()) return;
        open(*record, record->matches.matches.at(row));
        dialog->accept();
    };
    QObject::connect(hits, &QListWidget::currentRowChanged, button, [button](int row) { button->setEnabled(row >= 0); });
    QObject::connect(hits, &QListWidget::itemActivated, dialog, choose);
    QObject::connect(button, &QPushButton::clicked, dialog, choose);
    hits->setCurrentRow(0);
    dialog->open();
}

}
