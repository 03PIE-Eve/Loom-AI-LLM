#include "workspace_search_view.hpp"
#include <loom_ai/workspace_read_tool.hpp>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>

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

std::optional<QVector<WorkspaceSearchHit>> decodeHits(const QJsonArray& hits, const WorkspaceSearchRecord& record,
                                                       bool full)
{
    QVector<WorkspaceSearchHit> decoded;
    decoded.reserve(hits.size());
    const auto prefix = record.directory.isEmpty() ? QString{} : record.directory + '/';
    for (const auto& value : hits) {
        const auto hit = value.toObject();
        const auto file = hit.value("file").toString();
        if (!(full ? validWorkspaceReadPath(file) : relativePath(file)) || !file.startsWith(prefix)) return {};
        if (record.kind == WorkspaceQueryKind::Glob) {
            double modified = 0.0;
            if (full) {
                constexpr double maxExactInteger = 9007199254740991.0;
                modified = hit.value("modified_utc_ms").toDouble(std::numeric_limits<double>::quiet_NaN());
                if (hit.size() != 2 || !std::isfinite(modified) || std::trunc(modified) != modified ||
                    std::abs(modified) > maxExactInteger) return {};
            }
            decoded.append(WorkspacePathMatch{file, static_cast<qint64>(modified)});
            continue;
        }
        const auto excerpt = hit.value("excerpt");
        WorkspaceMatch match{file, hit.value("line").toInt(), {}, hit.value("sha256").toString().toLatin1()};
        const bool regex = record.kind == WorkspaceQueryKind::Regex;
        if (match.line < 1 || !digest(match.sha256)) return {};
        if (full) {
            constexpr int maxScannedBytes = 32 * 1024 * 1024;
            match.excerpt = excerpt.toString();
            if (hit.size() != (regex ? 6 : 4) || match.line > maxScannedBytes || !excerpt.isString() ||
                match.excerpt.size() > 240 || match.excerpt.contains(QChar::Null) ||
                (!regex && !match.excerpt.contains(record.query, Qt::CaseInsensitive))) return {};
        }
        if (regex) {
            const int column = hit.value("column").toInt(-1);
            const int length = hit.value("length").toInt(-1);
            const int limit = full ? 32 * 1024 * 1024 : std::numeric_limits<int>::max();
            if (column < 0 || length < 0 || column > limit - length) return {};
            decoded.append(WorkspaceRegexMatch{std::move(match), column, length});
        } else decoded.append(std::move(match));
    }
    return decoded;
}

bool sameMatch(const WorkspaceMatch& a, const WorkspaceMatch& b)
{
    return a.relativeFile == b.relativeFile && a.line == b.line && a.sha256 == b.sha256;
}

bool sameHit(const WorkspaceSearchHit& compact, const WorkspaceSearchHit& full)
{
    if (const auto* path = std::get_if<WorkspacePathMatch>(&compact)) {
        const auto* other = std::get_if<WorkspacePathMatch>(&full);
        return other && path->relativeFile == other->relativeFile;
    }
    if (const auto* regex = std::get_if<WorkspaceRegexMatch>(&compact)) {
        const auto* other = std::get_if<WorkspaceRegexMatch>(&full);
        return other && regex->column == other->column && regex->length == other->length && sameMatch(regex->match, other->match);
    }
    const auto* other = std::get_if<WorkspaceMatch>(&full);
    return other && sameMatch(std::get<WorkspaceMatch>(compact), *other);
}

QJsonObject lineHit(const WorkspaceMatch& match)
{
    return {{"file", match.relativeFile}, {"line", double(match.line)}, {"sha256", QString::fromLatin1(match.sha256)}};
}

QString encode(const WorkspaceSearchScope& scope, QJsonObject object, const QJsonArray& hits, bool truncated, int skippedFiles)
{
    object.insert("workspace", scope.workspaceId);
    object.insert("directory", scope.relativeDirectory);
    object.insert("scope_sha256", QString::fromLatin1(workspaceSearchScopeDigest(scope)));
    object.insert("hits", hits);
    object.insert("truncated", truncated);
    object.insert("skipped_files", skippedFiles);
    const auto data = QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
    return decodeWorkspaceSearchRecord(data) ? data : QString{};
}
}

std::optional<WorkspaceSearchRecord> decodeWorkspaceSearchRecord(const QString& metadata)
{
    const auto bytes = metadata.toUtf8();
    if (bytes.size() > maxMetadataBytes) return {};
    const auto object = QJsonDocument::fromJson(bytes).object();
    const int version = object.value("version").toInt();
    if ((version != 1 && version != 2) || !object.value("hits").isArray()) return {};
    WorkspaceSearchRecord record;
    record.workspaceId = object.value("workspace").toString();
    record.directory = object.value("directory").toString();
    record.query = object.value("query").toString();
    record.scopeSha256 = object.value("scope_sha256").toString().toLatin1();
    record.truncated = object.value("truncated").toBool();
    record.skippedFiles = object.value("skipped_files").toInt();
    const auto hits = object.value("hits").toArray();
    if (record.workspaceId.isEmpty() ||
        (!record.directory.isEmpty() && !relativePath(record.directory)) || !digest(record.scopeSha256) ||
        hits.size() > maxWorkspaceToolMatches) return {};
    if (version == 1) {
        if (record.query.trimmed().isEmpty() || record.query.size() > 160 || record.query.contains('\n') ||
            record.query.contains('\r') || record.query.contains(QChar::Null)) return {};
    } else {
        const auto kind = object.value("kind").toString();
        if ((kind != "glob" && kind != "regex") || !object.value("include").isString()) return {};
        record.kind = kind == "glob" ? WorkspaceQueryKind::Glob : WorkspaceQueryKind::Regex;
        record.include = object.value("include").toString();
        if (!validWorkspaceQuerySpec({*record.kind, record.query, record.include})) return {};
    }
    auto decoded = decodeHits(hits, record, false);
    if (!decoded) return {};
    record.hits = std::move(*decoded);
    return record;
}

void applyWorkspaceSearchArtifact(WorkspaceSearchRecord& record, const WorkspaceSearchArtifact& artifact)
{
    if (!record.truncated || artifact.body.isEmpty() || artifact.body.size() > maxWorkspaceSearchArtifactBytes ||
        workspaceSearchArtifactDigest(artifact.body) != artifact.sha256) return;
    const auto document = QJsonDocument::fromJson(artifact.body);
    if (!document.isObject() || document.toJson(QJsonDocument::Compact) != artifact.body) return;
    const auto object = document.object();
    const auto kind = !record.kind ? "literal" : *record.kind == WorkspaceQueryKind::Glob ? "glob" : "regex";
    const auto hits = object.value("hits");
    const auto truncated = object.value("truncated");
    const int skipped = object.value("skipped_files").toInt(-1);
    if (object.size() != 4 || object.value("kind").toString() != QLatin1String(kind) || !hits.isArray() || !truncated.isBool() ||
        skipped < 0 || skipped > 5000 || skipped != record.skippedFiles) return;
    const auto rows = hits.toArray();
    if (rows.size() <= record.hits.size() || rows.size() > maxWorkspaceSearchArtifactMatches) return;
    auto decoded = decodeHits(rows, record, true);
    if (!decoded) return;

    // The byte budget can skip a large match and admit a smaller one later.
    auto next = decoded->cbegin();
    for (const auto& compact : record.hits) {
        next = std::find_if(next, decoded->cend(), [&](const auto& hit) { return sameHit(compact, hit); });
        if (next == decoded->cend()) return;
        ++next;
    }
    record.hits = std::move(*decoded);
    record.truncated = truncated.toBool();
    record.fullResult = true;
}

QString workspaceSearchMetadata(const WorkspaceSearchScope& scope, const QString& query, const WorkspaceMatches& matches)
{
    QJsonArray hits;
    for (const auto& match : matches.matches) hits.append(lineHit(match));
    return encode(scope, {{"version", 1}, {"query", query}}, hits, matches.truncated, matches.skippedFiles);
}

QString workspaceQueryMetadata(const WorkspaceSearchScope& scope, const WorkspaceQuerySpec& query, const WorkspaceQueryResult& matches)
{
    if (!validWorkspaceQuerySpec(query)) return {};
    const bool glob = query.kind == WorkspaceQueryKind::Glob;
    QJsonArray hits;
    if (glob) {
        if (!matches.matches.isEmpty()) return {};
        for (const auto& path : matches.paths) hits.append(QJsonObject{{"file", path.relativeFile}});
    } else {
        if (!matches.paths.isEmpty()) return {};
        for (const auto& match : matches.matches) {
            auto hit = lineHit(match.match);
            hit.insert("column", match.column);
            hit.insert("length", match.length);
            hits.append(hit);
        }
    }
    const QJsonObject object{{"version", 2}, {"kind", glob ? "glob" : "regex"}, {"query", query.pattern}, {"include", query.include}};
    return encode(scope, object, hits, matches.truncated, matches.skippedFiles);
}

QDialog* showWorkspaceSearchRecord(QWidget* parent, WorkspaceSearchRecord record,
    std::function<void(const WorkspaceSearchRecord&, const WorkspaceSearchHit&)> open)
{
    auto* dialog = new QDialog(parent);
    dialog->setObjectName("loomAiWorkspaceSearchResults");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QObject::tr("本轮工作区检索"));
    auto* layout = new QVBoxLayout(dialog);
    const bool glob = record.kind == WorkspaceQueryKind::Glob;
    QString query = record.query;
    if (record.kind) query = QObject::tr("%1：%2").arg(glob ? QObject::tr("路径通配") : QObject::tr("正文正则"), query);
    const auto count = QString::number(record.hits.size());
    auto* description = new QLabel((glob ? QObject::tr("%1 · %2 个文件") : QObject::tr("%1 · %2 处匹配")).arg(query, count), dialog);
    description->setTextFormat(Qt::PlainText);
    if (record.truncated) description->setText(description->text() + QObject::tr(" · 部分结果"));
    if (!record.include.isEmpty()) description->setText(description->text() + QObject::tr("\n路径筛选：%1").arg(record.include));
    if (record.fullResult && record.skippedFiles)
        description->setText(description->text() + QObject::tr("\n跳过 %1 个文件").arg(record.skippedFiles));
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* hits = new QListWidget(dialog);
    hits->setObjectName("loomAiWorkspaceSearchResultRows");
    for (const auto& hit : record.hits) {
        if (const auto* path = std::get_if<WorkspacePathMatch>(&hit)) {
            hits->addItem(path->relativeFile);
        } else {
            const auto* regex = std::get_if<WorkspaceRegexMatch>(&hit);
            const auto& match = regex ? regex->match : std::get<WorkspaceMatch>(hit);
            hits->addItem(QObject::tr("%1 · 第 %2 行").arg(match.relativeFile, QString::number(match.line)));
        }
    }
    layout->addWidget(hits);
    hits->setVisible(!record.hits.isEmpty());
    if (record.fullResult && !glob) {
        auto* excerpt = new QPlainTextEdit(dialog);
        excerpt->setObjectName("loomAiWorkspaceSearchResultExcerpt");
        excerpt->setAccessibleName(QObject::tr("所选匹配的文本节录"));
        excerpt->setReadOnly(true);
        excerpt->setMaximumHeight(100);
        layout->addWidget(excerpt);
        QStringList excerpts;
        excerpts.reserve(record.hits.size());
        for (const auto& hit : record.hits) {
            const auto* regex = std::get_if<WorkspaceRegexMatch>(&hit);
            excerpts.append((regex ? regex->match : std::get<WorkspaceMatch>(hit)).excerpt);
        }
        QObject::connect(hits, &QListWidget::currentRowChanged, excerpt, [excerpt, excerpts = std::move(excerpts)](int row) {
            excerpt->setPlainText(excerpts.value(row));
        });
    }
    auto* button = new QPushButton(glob ? QObject::tr("打开文件") : QObject::tr("打开匹配行"), dialog);
    button->setObjectName("loomAiOpenWorkspaceSearchMatch");
    button->setVisible(!record.hits.isEmpty());
    button->setEnabled(false);
    layout->addWidget(button);
    auto choose = [record = std::move(record), hits, dialog, open = std::move(open)] {
        const int row = hits->currentRow();
        if (row < 0 || row >= record.hits.size()) return;
        open(record, record.hits.at(row));
        dialog->accept();
    };
    QObject::connect(hits, &QListWidget::currentRowChanged, button, [button](int row) { button->setEnabled(row >= 0); });
    QObject::connect(hits, &QListWidget::itemActivated, dialog, choose);
    QObject::connect(button, &QPushButton::clicked, dialog, choose);
    hits->setCurrentRow(0);
    dialog->open();
    return dialog;
}

}
