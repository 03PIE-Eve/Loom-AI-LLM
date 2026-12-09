#pragma once

#include <loom_ai/workspace_search.hpp>
#include <QCryptographicHash>
#include <QJsonDocument>

namespace loom_ai::ports {

inline constexpr char workspaceSearchPreset[] = "workspace-search";
inline constexpr char workspaceSearchToolName[] = "search_workspace_text";
inline constexpr char workspaceSearchToolKey[] = "loom.ai.harness.workspace-search";
inline constexpr char workspaceSearchAuthorizationKey[] = "loom.ai.model.workspace-search-authorization";
inline constexpr int maxWorkspaceToolMatches = 20;
inline constexpr int maxWorkspaceToolResultBytes = 4096;

struct WorkspaceSearchAction {
    QString runId, actionId, wireCallId, generation, query;
};

struct WorkspaceSearchScope {
    QString workspaceId;
    WorkspaceRoot root;
    QString relativeDirectory;
};

struct WorkspaceSearchTicket {
    QString id;
    QByteArray scopeSha256;
};

struct WorkspaceSearchReceipt {
    WorkspaceSearchAction action;
    QByteArray scopeSha256, resultSha256;
};

inline QByteArray workspaceSearchScopeDigest(const WorkspaceSearchScope& scope)
{
    const QJsonArray fields{scope.workspaceId, scope.root.path, scope.root.identity, scope.relativeDirectory};
    return QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex();
}

inline QByteArray workspaceSearchToolBody(const WorkspaceMatches& result)
{
    QJsonArray matches;
    for (const auto& match : result.matches)
        matches.append(QJsonObject{{"file", match.relativeFile}, {"line", double(match.line)}, {"excerpt", match.excerpt}});
    return QJsonDocument(QJsonObject{{"matches", matches}, {"truncated", result.truncated},
                                     {"skipped_files", result.skippedFiles}}).toJson(QJsonDocument::Compact);
}

// Harness owns review and execution settlement. The Agent supplies both the
// local action identity and the unmodified model tool call identifier.
class WorkspaceSearchToolPort {
public:
    virtual ~WorkspaceSearchToolPort() = default;
    virtual ToolDescription describe() const = 0;
    virtual Task execute(WorkspaceSearchAction, plugin_runtime::CancellationToken, Update, std::shared_ptr<ToolReply>) = 0;
    virtual bool answer(const QString& runId, const QString& actionId, bool allow) = 0;
};

// LLM owns the authorized Run. A successful checkout requires the owner's
// approval. Harness delivers complete only after committing its receipt.
class WorkspaceSearchAuthorizationPort {
public:
    virtual ~WorkspaceSearchAuthorizationPort() = default;
    virtual plugin_runtime::Result<WorkspaceSearchTicket> prepare(const WorkspaceSearchAction&) = 0;
    virtual plugin_runtime::Result<WorkspaceSearchScope> checkout(const WorkspaceSearchAction&, const QString& ticket) = 0;
    virtual plugin_runtime::Result<void> complete(const WorkspaceSearchReceipt&, const QString& ticket, const WorkspaceMatches&) = 0;
    virtual void discard(const WorkspaceSearchAction&, const QString& ticket) = 0;
};

} // namespace loom_ai::ports
