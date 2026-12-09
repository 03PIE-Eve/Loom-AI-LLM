#pragma once
#include <loom_ai/skill_routing.hpp>
#include <loom_ai/agent_presets.hpp>
#include "model_gateway.hpp"

namespace loom_ai {

struct SkillRoutingAdmission {
    QVector<ports::SkillRouteChoice> choices;
    std::function<bool()> stillAvailable;
    std::function<void(const QString&)> decided;
};

QVector<ports::SkillRouteChoice> routeDirectory(const QVector<ports::AgentPreset>& presets);
bool sameRouteDirectory(const QVector<ports::SkillRouteChoice>& left, const QVector<ports::SkillRouteChoice>& right);
void setRouteDirectory(ModelRequest& request, const QVector<ports::SkillRouteChoice>& choices);
// Nullopt is a protocol failure. An empty token is the direct-answer branch.
std::optional<QString> selectedSkill(const ModelResult& reply, const QVector<ports::SkillRouteChoice>& choices);
}
