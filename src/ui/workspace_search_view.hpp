#pragma once

#include <loom_ai/workspace_search_tool.hpp>
#include <functional>

class QWidget;

namespace loom::ai::ui {

struct WorkspaceSearchRecord {
    QString workspaceId, directory, query;
    QByteArray scopeSha256;
    loom_ai::ports::WorkspaceMatches matches;
};

QString workspaceSearchMetadata(const loom_ai::ports::WorkspaceSearchScope& scope, const QString& query,
                                const loom_ai::ports::WorkspaceMatches& matches);
void showWorkspaceSearchRecord(QWidget* parent, const QString& metadata,
                               std::function<void(const WorkspaceSearchRecord&, const loom_ai::ports::WorkspaceMatch&)> open);

}
