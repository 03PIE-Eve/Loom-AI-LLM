#pragma once

#include <loom_ai/workspace_search_tool.hpp>
#include <algorithm>

namespace loom_ai::ports {

inline constexpr char workspaceSearchArtifactKey[] = "loom.ai.harness.workspace-search-artifact";
inline constexpr int maxWorkspaceSearchArtifactMatches = 100;
inline constexpr int maxWorkspaceSearchArtifactBytes = 4 * 1024 * 1024;

struct WorkspaceSearchArtifactKey {
    QByteArray id;
    QString runId, actionId;
    QByteArray scopeSha256, projectionSha256;
};

struct WorkspaceSearchArtifact {
    QByteArray body, sha256;
};

inline QByteArray workspaceSearchArtifactDigest(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

inline bool validWorkspaceSearchArtifactKey(const WorkspaceSearchArtifactKey& key)
{
    const auto digest = [](const QByteArray& value) {
        return value.size() == 64 && std::all_of(value.cbegin(), value.cend(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        });
    };
    const auto identifier = [](const QString& value) {
        return !value.trimmed().isEmpty() && value.size() <= 256 &&
               std::none_of(value.cbegin(), value.cend(), [](QChar ch) { return ch.category() == QChar::Other_Control; });
    };
    return digest(key.id) && identifier(key.runId) && identifier(key.actionId) &&
           digest(key.scopeSha256) && digest(key.projectionSha256);
}

// The approval ticket stays between Harness and the live authorization owner.
// Only its derived ID may be kept with the committed conversation.
inline QByteArray workspaceSearchArtifactId(const QString& ticket, const WorkspaceSearchArtifactKey& key)
{
    const QJsonArray fields{QStringLiteral("loom.ai.workspace-search-artifact/v1"), ticket, key.runId, key.actionId,
                            QString::fromLatin1(key.scopeSha256), QString::fromLatin1(key.projectionSha256)};
    return workspaceSearchArtifactDigest(QJsonDocument(fields).toJson(QJsonDocument::Compact));
}

// Local view only. The body is compact UTF-8 JSON with kind, hits,
// truncated and skipped_files. Its digest is distinct from the model projection.
class WorkspaceSearchArtifactPort {
public:
    virtual ~WorkspaceSearchArtifactPort() = default;
    virtual plugin_runtime::Result<WorkspaceSearchArtifact> open(const WorkspaceSearchArtifactKey&) = 0;
};

} // namespace loom_ai::ports
