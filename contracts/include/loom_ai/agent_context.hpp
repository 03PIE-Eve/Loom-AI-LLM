#pragma once

#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char agentContextKey[] = "loom.ai.agent-context";

struct AgentContextMeasurement {
    bool supported = false;
    int promptTokens = 0;
    int contextLimit = 0;
    int availableOmissions = 0;
    QString preparedCall;
};

// Runs on the model owner's thread under the same active Run and authorization
// as ModelPort. The step always includes the full authenticated live continuation.
class AgentContextPort {
public:
    virtual ~AgentContextPort() = default;
    // Only oldest complete historical pairs may be omitted. The newest pair,
    // current question, tool definitions, and verified live continuation are kept.
    // A deterministic unsupported route returns supported=false with no receipt.
    // An absent receipt on a supported route means the measured prompt leaves no
    // output capacity. A new measurement invalidates the previous receipt.
    virtual Task measure(ModelStep, int omittedPairs, std::shared_ptr<AgentContextMeasurement>) = 0;

    // Consumes the receipt for this Run once and uses its frozen model request.
    virtual Task generateMeasured(QString runId, QString preparedCall, plugin_runtime::CancellationToken,
                                  Delta, std::shared_ptr<ModelReply>) = 0;
};

} // namespace loom_ai::ports
