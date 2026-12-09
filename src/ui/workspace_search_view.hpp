#pragma once

#include <loom_ai/workspace_query_tool.hpp>
#include <functional>
#include <optional>
#include <variant>

class QWidget;

namespace loom::ai::ui {

using WorkspaceSearchHit = std::variant<loom_ai::ports::WorkspaceMatch, loom_ai::ports::WorkspacePathMatch,
                                        loom_ai::ports::WorkspaceRegexMatch>;

struct WorkspaceSearchRecord {
    QString workspaceId, directory, query, include;
    QByteArray scopeSha256;
    std::optional<loom_ai::ports::WorkspaceQueryKind> kind;
    QVector<WorkspaceSearchHit> hits;
    bool truncated = false;
};

QString workspaceSearchMetadata(const loom_ai::ports::WorkspaceSearchScope& scope, const QString& query,
                                const loom_ai::ports::WorkspaceMatches& matches);
QString workspaceQueryMetadata(const loom_ai::ports::WorkspaceSearchScope& scope, const loom_ai::ports::WorkspaceQuerySpec& query,
                               const loom_ai::ports::WorkspaceQueryResult& matches);
void showWorkspaceSearchRecord(QWidget* parent, const QString& metadata,
                               std::function<void(const WorkspaceSearchRecord&, const WorkspaceSearchHit&)> open);

}
