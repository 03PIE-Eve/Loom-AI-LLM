#pragma once

#include <loom_ai/workspace_read_tool.hpp>

namespace loom_ai::ports {

inline constexpr char workspaceReadArtifactKey[] = "loom.ai.harness.workspace-read-artifact";
inline constexpr char workspaceReadArtifactAuthorizationKey[] = "loom.ai.model.workspace-read-artifact-authorization";
inline constexpr int maxWorkspaceReadArtifactBytes = 4 * 1024 * 1024;

struct WorkspaceReadArtifactKey {
    QByteArray id;
    QString workspaceId, runId, actionId;
    QByteArray selectionSha256, projectionSha256, fileSha256;
};

struct WorkspaceReadArtifact {
    QByteArray utf8;
};

inline bool validWorkspaceReadArtifactKey(const WorkspaceReadArtifactKey& key)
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
    return digest(key.id) && identifier(key.workspaceId) && identifier(key.runId) && identifier(key.actionId) &&
        digest(key.selectionSha256) && digest(key.projectionSha256) && digest(key.fileSha256);
}

// The private approval ticket stays in the live read transaction. Only the derived key may be retained.
inline QByteArray workspaceReadArtifactId(const QString& ticket, const WorkspaceReadArtifactKey& key)
{
    const QJsonArray fields{QStringLiteral("loom.ai.workspace-read-artifact/v1"), ticket, key.workspaceId, key.runId,
                            key.actionId, QString::fromLatin1(key.selectionSha256), QString::fromLatin1(key.projectionSha256),
                            QString::fromLatin1(key.fileSha256)};
    return QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex();
}

// The original bytes are for local viewing. Harness verifies fresh authorization and the committed action receipt.
class WorkspaceReadArtifactPort {
public:
    virtual ~WorkspaceReadArtifactPort() = default;
    virtual plugin_runtime::Result<WorkspaceReadArtifact> open(const WorkspaceReadArtifactKey&) = 0;
};

class WorkspaceReadArtifactAuthorizationPort {
public:
    virtual ~WorkspaceReadArtifactAuthorizationPort() = default;
    // Check the user's separate retention choice for this exact approved checkout, before Files dispatch.
    // A successful false leaves the read in excerpt-only mode. An authorization error fails the read.
    virtual plugin_runtime::Result<bool> retain(const WorkspaceReadAction&, const WorkspaceReadTicket&,
                                                 const WorkspaceReadSelection&) = 0;
    // Called after the original read receipt is accepted and the full result is durable.
    virtual plugin_runtime::Result<void> publish(const WorkspaceReadReceipt&, const QString& ticket,
                                                  const WorkspaceReadArtifactKey&) = 0;
    // The current owner verifies the persisted reference, current workspace and history before a local read.
    virtual plugin_runtime::Result<void> authorizeOpen(const WorkspaceReadArtifactKey&) = 0;
};

} // namespace loom_ai::ports
