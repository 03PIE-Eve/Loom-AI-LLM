#pragma once
#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char workspaceFilesKey[] = "loom.ai.workspace-files";
struct WorkspaceRoot {
    QString path, identity;
};
struct WorkspaceEntry {
    QString name;
    bool directory = false;
};
struct WorkspaceListing {
    QVector<WorkspaceEntry> entries;
    bool truncated = false;
};
struct WorkspaceText {
    QByteArray utf8, sha256;
};

// Owner-thread service; filesystem operations settle asynchronously. Relative paths use '/'.
// The empty directory refers to the root. Every operation verifies its stored identity.
class WorkspaceFilesPort {
public:
    virtual ~WorkspaceFilesPort() = default;
    virtual Task identify(QString absoluteRoot, plugin_runtime::CancellationToken, std::shared_ptr<WorkspaceRoot>) = 0;
    virtual Task list(WorkspaceRoot, QString relativeDirectory, plugin_runtime::CancellationToken,
                      std::shared_ptr<WorkspaceListing>) = 0;
    // Lossless UTF-8 bytes (up to 4 MiB) and lowercase hex SHA-256; a nonempty expected digest must match.
    virtual Task readText(WorkspaceRoot, QString relativeFile, QByteArray expectedSha256,
                          plugin_runtime::CancellationToken, std::shared_ptr<WorkspaceText>) = 0;
};
} // namespace loom_ai::ports
