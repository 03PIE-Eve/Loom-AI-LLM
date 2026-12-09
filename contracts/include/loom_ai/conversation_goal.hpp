#pragma once

#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char goalRoundKey[] = "loom.ai.agent.goal-round";
inline constexpr char goalModelKey[] = "loom.ai.model.goal-round";
inline constexpr int maxGoalRounds = 256;

struct GoalRoundId {
    QString runId;
    QString goalId;
    quint64 revision = 0;
    int number = 0;
};

enum class GoalDisposition { Continue, Complete, Blocked };

struct GoalRoundReply {
    QString report;
    GoalDisposition disposition = GoalDisposition::Blocked;
};

// Executes one admitted work round. The session owner commits its result and
// decides whether the conversation may admit a subsequent round.
class GoalRoundPort {
public:
    virtual ~GoalRoundPort() = default;
    virtual Task run(GoalRoundId, plugin_runtime::CancellationToken, std::shared_ptr<GoalRoundReply>) = 0;
};

// The session owner provides the approved goal, previous reports, and model
// settings to its gateway only after matching the complete round identity.
class GoalModelPort {
public:
    virtual ~GoalModelPort() = default;
    virtual Task evaluate(GoalRoundId, plugin_runtime::CancellationToken, std::shared_ptr<GoalRoundReply>) = 0;
};

} // namespace loom_ai::ports
