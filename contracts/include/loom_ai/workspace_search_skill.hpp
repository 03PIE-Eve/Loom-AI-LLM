#pragma once

#include <loom_ai/skills.hpp>
#include <algorithm>

namespace loom_ai::ports {

inline constexpr char workspaceSearchSkillId[] = "loom.workspace-search-review";
inline constexpr char workspaceSearchSkillModelKey[] = "loom.ai.model.workspace-search-skill.v1";

struct WorkspaceSearchSkillActivation {
    QString runId;
    QString presetId; // The exact user-selected Wuwe revision token.
    QString instructions;
    QString toolGeneration; // The live Harness generation for search_workspace_text.
};

inline bool isWorkspaceSearchSkillPreset(const QString& presetId)
{
    return skillCommandName(presetId) == QString::fromLatin1(workspaceSearchSkillId);
}

inline bool matchesWorkspaceSearchSkillActivation(const WorkspaceSearchSkillActivation& activation, const QString& runId,
                                                  const QString& selectedPreset, const QString& toolGeneration)
{
    const auto validId = [](const QString& value) {
        return !value.isEmpty() && value.size() <= 256 && value == value.trimmed() &&
            QString::fromUtf8(value.toUtf8()) == value &&
            std::none_of(value.cbegin(), value.cend(), [](QChar ch) {
                const auto category = ch.category();
                return category == QChar::Other_Control || category == QChar::Separator_Line ||
                    category == QChar::Separator_Paragraph;
            });
    };
    return validId(runId) && validId(toolGeneration) && activation.runId == runId &&
        activation.toolGeneration == toolGeneration && activation.presetId == selectedPreset &&
        isWorkspaceSearchSkillPreset(selectedPreset) && matchesSkillInstructions(selectedPreset, activation.instructions);
}

// The owner accepts activation once for an admitted Run with a current workspace and
// literal search binding. Activation enables its existing model entry point. Harness
// still owns per-action approval and execution. Cancellation or retirement invalidates the Run.
class WorkspaceSearchSkillModelPort {
public:
    virtual ~WorkspaceSearchSkillModelPort() = default;
    virtual Task activate(WorkspaceSearchSkillActivation, plugin_runtime::CancellationToken) = 0;
};

} // namespace loom_ai::ports
