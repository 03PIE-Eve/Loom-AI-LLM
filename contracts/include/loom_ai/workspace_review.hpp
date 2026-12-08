#pragma once

#include <loom_ai/workspace_files.hpp>

namespace loom_ai::ports {

inline constexpr char workspaceReviewKey[] = "loom.ai.workspace-review";

struct WorkspaceReviewFile {
    QString relativeFile;
    QByteArray utf8, sha256; // An empty digest marks unavailable text.
};

struct WorkspaceReviewSnapshot {
    WorkspaceRoot root;
    QString relativeDirectory;
    QVector<WorkspaceReviewFile> files;
    bool incomplete = false;
};

enum class WorkspaceReviewKind { Added, Modified, Removed, Unavailable };

struct WorkspaceReviewLine {
    QString text;
    int before = 0, after = 0; // 1-based. Zero marks an absent side.
};

struct WorkspaceReviewChange {
    QString relativeFile;
    WorkspaceReviewKind kind = WorkspaceReviewKind::Unavailable;
    int added = 0, removed = 0;
    QVector<WorkspaceReviewLine> lines;
    bool previewTruncated = false;
};

struct WorkspaceReviewReport {
    QVector<WorkspaceReviewChange> changes;
    bool incomplete = false;
};

// The desktop caller explicitly enables a pair of local captures within the
// same workspace root and scope. The results have no model or tool grants.
class WorkspaceReviewPort {
public:
    virtual ~WorkspaceReviewPort() = default;
    virtual Task capture(WorkspaceRoot, QString relativeDirectory, plugin_runtime::CancellationToken,
                         std::shared_ptr<WorkspaceReviewSnapshot>) = 0;
    virtual Task compare(WorkspaceReviewSnapshot before, WorkspaceReviewSnapshot after, plugin_runtime::CancellationToken,
                         std::shared_ptr<WorkspaceReviewReport>) = 0;
};

} // namespace loom_ai::ports
