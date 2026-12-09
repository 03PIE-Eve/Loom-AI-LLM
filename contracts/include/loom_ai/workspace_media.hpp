#pragma once

#include <loom_ai/workspace_files.hpp>

namespace loom_ai::ports {

inline constexpr char workspaceMediaKey[] = "loom.ai.workspace-media";
inline constexpr int maxWorkspaceMediaDimension = 1600;
inline constexpr int maxWorkspaceMediaPngBytes = 12 * 1024 * 1024;

struct WorkspaceMediaPreview {
    QByteArray png;
    QByteArray sha256; // Lowercase hex SHA-256 of the original file bytes.
    QString mediaType;
    int page = 0, pageCount = 0;
};

// Optional owner-thread service with asynchronous settlement. Each render
// verifies the stored workspace root identity and uses a '/'-separated path.
// A still image has one page. Page 0 can open a file with no expected digest.
// Later pages require the digest from that initial render to bind the version.
// A successful task returns normalized PNG bytes for local display only.
class WorkspaceMediaPort {
public:
    virtual ~WorkspaceMediaPort() = default;
    virtual Task render(WorkspaceRoot root, QString relativeFile, int page, QByteArray expectedSha256,
                        plugin_runtime::CancellationToken cancel, std::shared_ptr<WorkspaceMediaPreview> output) = 0;
};

} // namespace loom_ai::ports
