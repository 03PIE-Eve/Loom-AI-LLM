#pragma once

#include <loom_ai/workspace_search_tool.hpp>
#include <QTextCodec>
#include <algorithm>
#include <optional>
#include <tuple>

namespace loom_ai::ports {

inline constexpr char workspaceReadToolKey[] = "loom.ai.harness.workspace-read";
inline constexpr char workspaceReadAuthorizationKey[] = "loom.ai.model.workspace-read-authorization";
inline constexpr char workspaceReadToolName[] = "read_workspace_file";

struct WorkspaceReadAction {
    QString runId, actionId, wireCallId, generation, relativeFile;

    bool operator==(const WorkspaceReadAction& rhs) const
    {
        return std::tie(runId, actionId, wireCallId, generation, relativeFile) ==
               std::tie(rhs.runId, rhs.actionId, rhs.wireCallId, rhs.generation, rhs.relativeFile);
    }
};

struct WorkspaceReadSelection {
    WorkspaceSearchScope scope;
    QString relativeFile;
    // Literal and regex results require the discovered content digest.
    // Glob results identify paths only and permit the current content after approval.
    QByteArray expectedSha256;
    qint64 firstLine = 1;
};

struct WorkspaceReadTicket {
    QString id;
    QByteArray selectionSha256;
};

struct WorkspaceReadReceipt {
    WorkspaceReadAction action;
    QByteArray selectionSha256, fileSha256, resultSha256;
};

inline bool validWorkspaceReadPath(const QString& path)
{
    if (path.isEmpty() || path.size() > maxWorkspaceToolResultBytes || path.contains('\\') || path.contains(':') ||
        std::any_of(path.cbegin(), path.cend(), [](QChar c) { return c.category() == QChar::Other_Control; })) return false;
    for (const auto& part : path.split('/'))
        if (part.isEmpty() || part == "." || part == "..") return false;
    return true;
}

inline ToolDescription workspaceReadToolDescription(const QString& generation)
{
    const auto name = QString::fromLatin1(workspaceReadToolName);
    const QJsonObject file{{"type", "string"}, {"description", "Exact relative filename from this run's search results."}};
    const QJsonObject parameters{{"type", "object"}, {"properties", QJsonObject{{"file", file}}},
        {"required", QJsonArray{"file"}}, {"additionalProperties", false}};
    return {name, generation, {{"name", name}, {"description", "Request approval to read a bounded excerpt from one discovered file."},
        {"parameters", parameters}}};
}

inline std::optional<QString> workspaceReadToolArguments(const QString& json)
{
    if (json.size() > 6 * maxWorkspaceToolResultBytes + 64) return {};
    const auto args = QJsonDocument::fromJson(json.toUtf8()).object();
    const auto file = args.value("file").toString();
    if (args.size() != 1 || !validWorkspaceReadPath(file)) return {};
    // Reject duplicate keys collapsed by QJsonObject.
    bool quoted = false;
    for (int i = 0; i < json.size(); ++i) {
        const auto ch = json.at(i);
        if (quoted && ch == '\\') ++i;
        else if (ch == '"') quoted = !quoted;
        else if (!quoted && ch == ',') return {};
    }
    return file;
}

inline QByteArray workspaceReadSelectionDigest(const WorkspaceReadSelection& selection)
{
    const QJsonArray fields{QString::fromLatin1(workspaceSearchScopeDigest(selection.scope)), selection.relativeFile,
                            QString::fromLatin1(selection.expectedSha256), double(selection.firstLine)};
    return QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex();
}

inline std::optional<QByteArray> workspaceReadToolBody(const WorkspaceReadSelection& selection, const WorkspaceText& snapshot)
{
    constexpr int maxSnapshotBytes = 4 * 1024 * 1024;
    if (!validWorkspaceReadPath(selection.relativeFile) || selection.firstLine < 1 || snapshot.utf8.size() > maxSnapshotBytes ||
        QCryptographicHash::hash(snapshot.utf8, QCryptographicHash::Sha256).toHex() != snapshot.sha256 ||
        (!selection.expectedSha256.isEmpty() && selection.expectedSha256 != snapshot.sha256)) return {};
    QTextCodec::ConverterState state;
    const auto text = QTextCodec::codecForName("UTF-8")->toUnicode(snapshot.utf8.constData(), snapshot.utf8.size(), &state);
    if (state.invalidChars || state.remainingChars || text.contains(QChar::Null)) return {};
    int position = 0;
    for (qint64 line = 1; line < selection.firstLine; ++line) {
        position = text.indexOf('\n', position);
        if (position < 0) return {};
        ++position;
    }
    const auto remaining = text.size() - position;
    const auto serialize = [&](int length) {
        if (length && position + length < text.size() && text.at(position + length - 1).isHighSurrogate()) --length;
        return QJsonDocument(QJsonObject{{"file", selection.relativeFile}, {"first_line", double(selection.firstLine)},
            {"text", text.mid(position, length)}, {"truncated", position != 0 || length != remaining}}).toJson(QJsonDocument::Compact);
    };
    auto body = serialize(0);
    if (body.size() > maxWorkspaceToolResultBytes) return {};
    int left = 1, right = std::min(remaining, maxWorkspaceToolResultBytes);
    while (left <= right) {
        const auto length = (left + right) / 2;
        auto candidate = serialize(length);
        if (candidate.size() <= maxWorkspaceToolResultBytes) {
            body = std::move(candidate);
            left = length + 1;
        } else {
            right = length - 1;
        }
    }
    return body;
}

class WorkspaceReadToolPort {
public:
    virtual ~WorkspaceReadToolPort() = default;
    virtual ToolDescription describe() const = 0;
    virtual Task execute(WorkspaceReadAction, plugin_runtime::CancellationToken, Update, std::shared_ptr<ToolReply>) = 0;
    virtual bool answer(const QString& runId, const QString& actionId, bool allow) = 0;
};

class WorkspaceReadAuthorizationPort {
public:
    virtual ~WorkspaceReadAuthorizationPort() = default;
    virtual plugin_runtime::Result<WorkspaceReadTicket> prepare(const WorkspaceReadAction&) = 0;
    virtual plugin_runtime::Result<WorkspaceReadSelection> checkout(const WorkspaceReadAction&, const QString& ticket) = 0;
    virtual plugin_runtime::Result<void> complete(const WorkspaceReadReceipt&, const QString& ticket, const WorkspaceText&) = 0;
    virtual void discard(const WorkspaceReadAction&, const QString& ticket) = 0;
};

} // namespace loom_ai::ports
