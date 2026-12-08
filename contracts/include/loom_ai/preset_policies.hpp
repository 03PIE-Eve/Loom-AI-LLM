#pragma once
#include <loom_ai/ports.hpp>

namespace loom_ai::ports {
inline constexpr char agentPresetPoliciesKey[] = "loom.ai.agent.preset-policies";
struct AgentPresetPolicy { QString id; bool acceptsMaterials; };
class AgentPresetPoliciesPort {
public:
    virtual ~AgentPresetPoliciesPort() = default;
    virtual QVector<AgentPresetPolicy> policies() const = 0;
};
} // namespace loom_ai::ports
