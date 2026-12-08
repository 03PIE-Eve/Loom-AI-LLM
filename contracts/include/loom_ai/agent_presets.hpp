#pragma once
#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char agentPresetsKey[] = "loom.ai.agent.presets";

struct AgentPreset {
    QString id;
    QString label;
};

struct PresetRunInput {
    RunInput run;
    QString presetId; // Empty uses the same default as AgentPort::start.
};

// Optional interface introduced in contracts 1.1. AgentPort v1 keeps its original ABI.
class AgentPresetPort {
public:
    virtual ~AgentPresetPort() = default;
    virtual QVector<AgentPreset> presets() const = 0;
    virtual Task start(PresetRunInput, Delta, Update, std::shared_ptr<AgentReply>) = 0;
};

} // namespace loom_ai::ports
