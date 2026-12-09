#pragma once

#include <loom_ai/skills.hpp>

namespace loom_ai::ports {

inline constexpr char skillRoutingKey[] = "loom.ai.model.skill-routing";
inline constexpr int maxSkillRouteChoices = 33;

struct SkillRouteChoice {
    QString name, presetId, label;
};

inline QString skillRouteName(const QString& presetId)
{
    constexpr int prefixLength = 6; // "skill:"
    return isSkillPreset(presetId) ? presetId.mid(prefixLength, presetId.indexOf('#') - prefixLength) : QString{};
}

// The model owner admits a current-message-only Run. The first call may
// answer directly or select one published revision through the "skill"
// function with an exact name. Only that revision is eligible for apply.
class SkillRoutingPort {
public:
    virtual ~SkillRoutingPort() = default;
    virtual Task choose(QString runId, QVector<SkillRouteChoice>, plugin_runtime::CancellationToken,
                        Delta, std::shared_ptr<ModelReply>) = 0;
    virtual Task apply(QString runId, QString presetId, QString instructions, plugin_runtime::CancellationToken,
                       Delta, std::shared_ptr<ModelReply>) = 0;
};

} // namespace loom_ai::ports
