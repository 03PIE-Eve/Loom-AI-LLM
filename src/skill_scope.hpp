#pragma once
#include <loom_ai/skills.hpp>

namespace loom_ai {
// Reserve the entire family even when an obsolete caller supplies a malformed token.
inline bool isSkillFamily(const QString& preset) { return preset.startsWith(QStringLiteral("skill:")); }

inline bool usesOnlyCurrentText(const QString& preset)
{
    return preset == QStringLiteral("delegated-review") || preset == QStringLiteral("skill-routing") || isSkillFamily(preset);
}
} // namespace loom_ai
