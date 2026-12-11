#pragma once

#include <loom_ai/conversation_goal.hpp>
#include <limits>
#include <optional>
#include <variant>

namespace loom_ai::ports {

inline constexpr char goalControlRoundKey[] = "loom.ai.agent.goal-control.v1";
inline constexpr char goalControlModelKey[] = "loom.ai.model.goal-control.v1";
inline constexpr char getCurrentGoalToolName[] = "get_current_goal";
inline constexpr char proposeGoalPauseToolName[] = "propose_goal_pause";
inline constexpr int maxGoalControlSteps = 3;

struct GoalControlScope {
    QString historyId, conversationId, workspaceId, attemptId;
    GoalRoundId round;
};

enum class GoalControlAction { ReadCurrent, ProposePause };

struct GoalControlCall {
    GoalControlScope scope;
    int step = 0; // The generation step in which the provider returned this call.
    QString modelCallId;
    GoalControlAction action = GoalControlAction::ReadCurrent;
};

struct GoalControlSnapshot {
    QString objective;
    int roundLimit = 0;
};

struct GoalControlReceipt {
    GoalControlCall call;
    std::optional<GoalControlSnapshot> snapshot; // Supplied on read. A pause receipt is a proposal.
};

struct GoalControlStep {
    GoalControlScope scope;
    int number = 0;
    std::optional<GoalControlReceipt> previous;
};

using GoalControlStepReply = std::variant<GoalRoundReply, GoalControlCall>;

struct GoalControlRoundResult {
    GoalRoundReply reply;
    std::optional<GoalControlCall> pause; // The exact accepted proposal, if any.
};

namespace goal_control_detail {

inline bool validEncoding(const QString& text)
{
    for (int i = 0; i < text.size(); ++i) {
        const auto ch = text.at(i);
        if (ch.isHighSurrogate()) {
            if (++i == text.size() || !text.at(i).isLowSurrogate()) return false;
        } else if (ch.isLowSurrogate() || ch.isNull()) return false;
    }
    return true;
}

inline bool validId(const QString& text)
{
    if (text.isEmpty() || text.size() > 256 || text != text.trimmed() || !validEncoding(text)) return false;
    for (const auto ch : text) {
        const auto category = ch.category();
        if (category == QChar::Other_Control || category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
            return false;
    }
    return true;
}

inline bool validGoalText(const QString& text)
{
    return text.size() <= 8192 && !text.trimmed().isEmpty() && validEncoding(text);
}

} // namespace goal_control_detail

inline const char* goalControlToolName(GoalControlAction action)
{
    switch (action) {
    case GoalControlAction::ReadCurrent: return getCurrentGoalToolName;
    case GoalControlAction::ProposePause: return proposeGoalPauseToolName;
    }
    return nullptr;
}

inline bool validGoalControlScope(const GoalControlScope& scope)
{
    using goal_control_detail::validId;
    const auto& round = scope.round;
    return validId(scope.historyId) && validId(scope.conversationId) && validId(scope.attemptId) &&
        (scope.workspaceId.isEmpty() || validId(scope.workspaceId)) && validId(round.runId) && validId(round.goalId) &&
        round.revision > 0 && round.revision <= quint64(std::numeric_limits<qint64>::max()) &&
        round.number >= 1 && round.number <= maxGoalRounds;
}

inline bool sameGoalControlScope(const GoalControlScope& left, const GoalControlScope& right)
{
    return left.historyId == right.historyId && left.conversationId == right.conversationId &&
        left.workspaceId == right.workspaceId && left.attemptId == right.attemptId &&
        left.round.runId == right.round.runId && left.round.goalId == right.round.goalId &&
        left.round.revision == right.round.revision && left.round.number == right.round.number;
}

inline bool validGoalControlCall(const GoalControlScope& expected, const GoalControlCall& call)
{
    return validGoalControlScope(expected) && sameGoalControlScope(expected, call.scope) &&
        call.step >= 1 && call.step < maxGoalControlSteps && goalControlToolName(call.action) &&
        (call.action != GoalControlAction::ReadCurrent || call.step == 1) &&
        goal_control_detail::validId(call.modelCallId);
}

inline bool sameGoalControlCall(const GoalControlCall& left, const GoalControlCall& right)
{
    return sameGoalControlScope(left.scope, right.scope) && left.step == right.step &&
        left.modelCallId == right.modelCallId && left.action == right.action;
}

inline bool validGoalControlReceipt(const GoalControlCall& expected, const GoalControlReceipt& receipt)
{
    if (!validGoalControlCall(expected.scope, expected) || !sameGoalControlCall(expected, receipt.call)) return false;
    if (expected.action == GoalControlAction::ProposePause) return !receipt.snapshot;
    return receipt.snapshot && goal_control_detail::validGoalText(receipt.snapshot->objective) &&
        receipt.snapshot->roundLimit >= expected.scope.round.number && receipt.snapshot->roundLimit <= maxGoalRounds;
}

inline bool validGoalControlStep(const GoalControlScope& expected, const GoalControlStep& step)
{
    if (!validGoalControlScope(expected) || !sameGoalControlScope(expected, step.scope) ||
        step.number < 1 || step.number > maxGoalControlSteps) return false;
    if (step.number == 1) return !step.previous;
    if (!step.previous) return false;
    const auto& call = step.previous->call;
    return sameGoalControlScope(expected, call.scope) && call.step == step.number - 1 &&
        validGoalControlReceipt(call, *step.previous);
}

// Project an accepted receipt to the model. Owner identifiers and the provider call ID stay in the envelope.
inline QJsonObject goalControlToolPayload(const GoalControlReceipt& receipt)
{
    if (!validGoalControlReceipt(receipt.call, receipt)) return {};
    if (!receipt.snapshot) return {{QStringLiteral("status"), QStringLiteral("proposed")}};
    return {{QStringLiteral("status"), QStringLiteral("running")},
        {QStringLiteral("objective"), receipt.snapshot->objective},
        {QStringLiteral("round"), receipt.call.scope.round.number},
        {QStringLiteral("round_limit"), receipt.snapshot->roundLimit}};
}

inline bool validGoalControlRoundResult(const GoalControlScope& expected, const GoalControlRoundResult& result)
{
    const auto disposition = result.reply.disposition;
    return validGoalControlScope(expected) && goal_control_detail::validGoalText(result.reply.report) &&
        (disposition == GoalDisposition::Continue || disposition == GoalDisposition::Complete ||
         disposition == GoalDisposition::Blocked) &&
        (!result.pause || (result.pause->action == GoalControlAction::ProposePause && validGoalControlCall(expected, *result.pause)));
}

class GoalControlRoundPort {
public:
    virtual ~GoalControlRoundPort() = default;
    // Wuwe runs one already admitted round. A returned pause is a proposal for owner settlement.
    virtual Task run(GoalControlScope, plugin_runtime::CancellationToken, std::shared_ptr<GoalControlRoundResult>) = 0;
};

class GoalControlModelPort {
public:
    virtual ~GoalControlModelPort() = default;
    // The owner assembles the approved prompt and narrows the offers to the two fixed empty-argument tools.
    // After a pause proposal this route only accepts a final report. Duplicate steps or calls dispatch nothing.
    virtual Task generate(GoalControlStep, plugin_runtime::CancellationToken, std::shared_ptr<GoalControlStepReply>) = 0;
    // Resolve only the exact call issued by the most recent accepted generation. A pause never changes goal
    // state here. The owner commits it with the verified report and usage at settlement. Failures leave output untouched.
    virtual Task invokeTool(GoalControlCall, plugin_runtime::CancellationToken, std::shared_ptr<GoalControlReceipt>) = 0;
};

} // namespace loom_ai::ports
