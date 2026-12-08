#pragma once

#include <loom_ai/workspace_files.hpp>

namespace loom_ai::ports {

inline constexpr char workspaceSearchKey[] = "loom.ai.workspace-search";

struct WorkspaceMatch {
    QString relativeFile;
    qint64 line = 0;
    QString excerpt;
    QByteArray sha256;
};

struct WorkspaceMatches {
    QVector<WorkspaceMatch> matches;
    int skippedFiles = 0;
    bool truncated = false;
};

// Search verified UTF-8 files under the selected root (or one relative directory).
// Results are bounded, and expose byte digests for subsequent verified previews.
class WorkspaceSearchPort {
public:
    virtual ~WorkspaceSearchPort() = default;
    virtual Task search(WorkspaceRoot root, QString relativeDirectory, QString query,
                        plugin_runtime::CancellationToken cancel, std::shared_ptr<WorkspaceMatches> output) = 0;
};

} // namespace loom_ai::ports
