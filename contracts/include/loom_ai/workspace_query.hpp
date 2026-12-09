#pragma once

#include <loom_ai/workspace_search.hpp>

namespace loom_ai::ports {

inline constexpr char workspaceQueryKey[] = "loom.ai.workspace-query";
inline constexpr int maxWorkspaceQueryPattern = 1024;
inline constexpr int maxWorkspaceQueryMatches = 100;

enum class WorkspaceQueryKind { Glob, Regex };

struct WorkspaceQuerySpec {
    WorkspaceQueryKind kind = WorkspaceQueryKind::Glob;
    QString pattern;
    QString include;
};

struct WorkspacePathMatch {
    QString relativeFile;
    qint64 modifiedUtcMilliseconds = 0;
};

struct WorkspaceRegexMatch {
    WorkspaceMatch match;
    // Zero-based UTF-16 column of the verified line. A zero length is a cursor position.
    int column = 0;
    int length = 0;
};

struct WorkspaceQueryResult {
    QVector<WorkspacePathMatch> paths;
    QVector<WorkspaceRegexMatch> matches;
    int skippedFiles = 0;
    bool truncated = false;
};

// The directory is relative to the verified root. Glob returns path hits and
// Regex returns text hits. Both kinds return paths relative to the root.
class WorkspaceQueryPort {
public:
    virtual ~WorkspaceQueryPort() = default;
    virtual Task query(WorkspaceRoot root, QString relativeDirectory, WorkspaceQuerySpec query,
                       plugin_runtime::CancellationToken, std::shared_ptr<WorkspaceQueryResult>) = 0;
};

} // namespace loom_ai::ports
