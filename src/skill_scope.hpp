#pragma once
#include <loom_ai/skills.hpp>
#include <loom_ai/workspace_search_skill.hpp>
#include <loom_ai/workspace_search_tool.hpp>

namespace loom_ai {
// Reserve the entire family even when an obsolete caller supplies a malformed token.
inline bool isSkillFamily(const QString& preset) { return preset.startsWith(QStringLiteral("skill:")); }

inline bool usesOnlyCurrentText(const QString& preset)
{
    return preset == QStringLiteral("delegated-review") || preset == QStringLiteral("skill-routing") || isSkillFamily(preset);
}

inline bool usesWorkspaceSearch(const QString& preset)
{
    return preset == ports::workspaceSearchPreset || ports::isWorkspaceSearchSkillPreset(preset);
}
} // namespace loom_ai
