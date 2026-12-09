#pragma once

#include <loom_ai/workspace_query.hpp>
#include <loom_ai/workspace_search_tool.hpp>
#include <optional>

namespace loom_ai::ports {

inline constexpr char workspaceQueryToolKey[] = "loom.ai.harness.workspace-query";
inline constexpr char workspaceQueryAuthorizationKey[] = "loom.ai.model.workspace-query-authorization";
inline constexpr char workspaceGlobToolName[] = "find_workspace_paths";
inline constexpr char workspaceRegexToolName[] = "search_workspace_regex";

struct WorkspaceQueryAction {
    QString runId, actionId, wireCallId, generation;
    WorkspaceQuerySpec query;
};

struct WorkspaceQueryReceipt {
    WorkspaceQueryAction action;
    QByteArray scopeSha256, resultSha256;
};

inline bool validWorkspaceQuerySpec(const WorkspaceQuerySpec& query)
{
    if (query.kind != WorkspaceQueryKind::Glob && query.kind != WorkspaceQueryKind::Regex) return false;
    const auto singleLine = [](const QString& value) {
        return value.size() <= maxWorkspaceQueryPattern && !value.contains('\r') && !value.contains('\n') && !value.contains(QChar::Null);
    };
    if (query.kind == WorkspaceQueryKind::Glob && (!query.include.isEmpty() || query.pattern.trimmed().isEmpty())) return false;
    return !query.pattern.isEmpty() && singleLine(query.pattern) && singleLine(query.include);
}

inline QString workspaceQueryToolName(WorkspaceQueryKind kind)
{
    return QString::fromLatin1(kind == WorkspaceQueryKind::Glob ? workspaceGlobToolName : workspaceRegexToolName);
}

inline ToolDescription workspaceQueryToolDescription(WorkspaceQueryKind kind, const QString& generation)
{
    const bool glob = kind == WorkspaceQueryKind::Glob;
    const auto name = workspaceQueryToolName(kind);
    QJsonObject fields{{"pattern", QJsonObject{{"type", "string"}, {"description", glob ?
        "Relative file path glob. Supports recursive and brace patterns." : "Single-line ripgrep regular expression."}}}};
    if (!glob) fields.insert("include", QJsonObject{{"type", "string"}, {"description", "Optional file path glob."}});
    const QJsonObject schema{{"type", "object"}, {"properties", fields}, {"required", QJsonArray{"pattern"}},
        {"additionalProperties", false}};
    return {name, generation, {{"name", name}, {"description", glob ? "Find file paths in the approved workspace directory." :
        "Find lines matching a regular expression in the approved workspace directory."}, {"parameters", schema}}};
}

inline std::optional<WorkspaceQuerySpec> workspaceQueryToolArguments(const QString& name, const QString& json)
{
    if (json.size() > 12 * maxWorkspaceQueryPattern + 128 || (name != workspaceGlobToolName && name != workspaceRegexToolName)) return {};
    const auto args = QJsonDocument::fromJson(json.toUtf8()).object();
    const auto kind = name == workspaceGlobToolName ? WorkspaceQueryKind::Glob : WorkspaceQueryKind::Regex;
    const bool hasInclude = args.contains("include");
    if (!args.value("pattern").isString() || args.size() != 1 + int(hasInclude) ||
        (hasInclude && (kind != WorkspaceQueryKind::Regex || !args.value("include").isString()))) return {};
    // All fields are strings. Counting field separators also rejects duplicate keys collapsed by QJsonObject.
    bool quoted = false;
    int separators = 0;
    for (int i = 0; i < json.size(); ++i) {
        const auto ch = json.at(i);
        if (quoted && ch == '\\') ++i;
        else if (ch == '"') quoted = !quoted;
        else if (!quoted && ch == ',') ++separators;
    }
    if (separators != args.size() - 1) return {};
    WorkspaceQuerySpec spec{kind, args.value("pattern").toString(), args.value("include").toString()};
    return validWorkspaceQuerySpec(spec) ? std::optional<WorkspaceQuerySpec>{std::move(spec)} : std::nullopt;
}

inline QByteArray workspaceQueryToolBody(WorkspaceQueryKind kind, const WorkspaceQueryResult& result)
{
    const bool glob = kind == WorkspaceQueryKind::Glob;
    QJsonArray hits;
    if (glob) {
        for (const auto& hit : result.paths)
            hits.append(QJsonObject{{"file", hit.relativeFile}, {"modified_utc_ms", double(hit.modifiedUtcMilliseconds)}});
    } else {
        for (const auto& hit : result.matches)
            hits.append(QJsonObject{{"file", hit.match.relativeFile}, {"line", double(hit.match.line)},
                                    {"column", hit.column}, {"length", hit.length}, {"excerpt", hit.match.excerpt}});
    }
    return QJsonDocument(QJsonObject{{glob ? "paths" : "matches", hits}, {"truncated", result.truncated},
                                    {"skipped_files", result.skippedFiles}}).toJson(QJsonDocument::Compact);
}

// The optional pattern provider uses the same per-Run approval and journal as literal search.
class WorkspaceQueryToolPort {
public:
    virtual ~WorkspaceQueryToolPort() = default;
    virtual QVector<ToolDescription> tools() const = 0;
    virtual Task execute(WorkspaceQueryAction, plugin_runtime::CancellationToken, Update, std::shared_ptr<ToolReply>) = 0;
    virtual bool answer(const QString& runId, const QString& actionId, bool allow) = 0;
};

class WorkspaceQueryAuthorizationPort {
public:
    virtual ~WorkspaceQueryAuthorizationPort() = default;
    virtual plugin_runtime::Result<WorkspaceSearchTicket> prepare(const WorkspaceQueryAction&) = 0;
    virtual plugin_runtime::Result<WorkspaceSearchScope> checkout(const WorkspaceQueryAction&, const QString& ticket) = 0;
    virtual plugin_runtime::Result<void> complete(const WorkspaceQueryReceipt&, const QString& ticket, const WorkspaceQueryResult&) = 0;
    virtual void discard(const WorkspaceQueryAction&, const QString& ticket) = 0;
};

} // namespace loom_ai::ports
