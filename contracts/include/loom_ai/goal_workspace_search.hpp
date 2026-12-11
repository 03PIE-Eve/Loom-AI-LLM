#pragma once

#include <loom_ai/goal_control.hpp>
#include <loom_ai/workspace_search_tool.hpp>
#include <algorithm>

namespace loom_ai::ports {

inline constexpr char goalWorkspaceSearchRoundKey[] = "loom.ai.agent.goal-workspace-search.v1";
inline constexpr char goalWorkspaceSearchModelKey[] = "loom.ai.model.goal-workspace-search.v1";

struct GoalWorkspaceSearchRequest {
    GoalControlScope scope;
    QString generation; // The actual Harness generation approved for this run.
    QByteArray scopeSha256; // Digest of the approved physical root and selected relative directory.
};

struct GoalWorkspaceSearchCall {
    GoalControlScope scope;
    int step = 0;
    QString modelCallId;
    QString query;
};

struct GoalWorkspaceSearchInvocation {
    GoalWorkspaceSearchCall call;
    QString actionId; // The local action allocated by Wuwe. The model supplies only the call ID and query.
};

struct GoalWorkspaceSearchReceipt {
    GoalWorkspaceSearchInvocation invocation;
    WorkspaceSearchReceipt receipt;
};

using GoalWorkspaceSearchStepReceipt = std::variant<GoalControlReceipt, GoalWorkspaceSearchReceipt>;

struct GoalWorkspaceSearchStep {
    GoalControlScope scope;
    int number = 0;
    std::optional<GoalWorkspaceSearchStepReceipt> previous;
};

using GoalWorkspaceSearchStepReply = std::variant<GoalRoundReply, GoalControlCall, GoalWorkspaceSearchCall>;

struct GoalWorkspaceSearchRoundResult {
    GoalControlRoundResult goal;
    std::optional<GoalWorkspaceSearchReceipt> search;
};

namespace goal_workspace_search_detail {
inline bool validDigest(const QByteArray& value)
{
    return value.size() == 64 && std::all_of(value.cbegin(), value.cend(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}

inline bool sameAction(const WorkspaceSearchAction& left, const WorkspaceSearchAction& right)
{
    return left.runId == right.runId && left.actionId == right.actionId && left.wireCallId == right.wireCallId &&
        left.generation == right.generation && left.query == right.query;
}
}

inline bool validGoalWorkspaceSearchRequest(const GoalWorkspaceSearchRequest& request)
{
    return validGoalControlScope(request.scope) && !request.scope.workspaceId.isEmpty() &&
        goal_control_detail::validId(request.generation) && goal_workspace_search_detail::validDigest(request.scopeSha256);
}

inline bool validGoalWorkspaceSearchCall(const GoalWorkspaceSearchRequest& request, const GoalWorkspaceSearchCall& call)
{
    return validGoalWorkspaceSearchRequest(request) && sameGoalControlScope(request.scope, call.scope) &&
        call.step >= 1 && call.step < maxGoalControlSteps && goal_control_detail::validId(call.modelCallId) &&
        call.query.size() <= 160 && !call.query.trimmed().isEmpty() && goal_control_detail::validEncoding(call.query) &&
        !call.query.contains(QLatin1Char('\r')) && !call.query.contains(QLatin1Char('\n')) &&
        !call.query.contains(QChar::LineSeparator) && !call.query.contains(QChar::ParagraphSeparator);
}

inline std::optional<WorkspaceSearchAction> goalWorkspaceSearchAction(const GoalWorkspaceSearchRequest& request,
                                                                    const GoalWorkspaceSearchInvocation& invocation)
{
    const auto& call = invocation.call;
    if (!validGoalWorkspaceSearchCall(request, call) || !goal_control_detail::validId(invocation.actionId)) return std::nullopt;
    return WorkspaceSearchAction{request.scope.round.runId, invocation.actionId, call.modelCallId, request.generation, call.query};
}

inline bool validGoalWorkspaceSearchReceipt(const GoalWorkspaceSearchRequest& request,
                                           const GoalWorkspaceSearchInvocation& expected, const GoalWorkspaceSearchReceipt& receipt)
{
    const auto action = goalWorkspaceSearchAction(request, expected);
    const auto actual = goalWorkspaceSearchAction(request, receipt.invocation);
    return action && actual && expected.call.step == receipt.invocation.call.step &&
        goal_workspace_search_detail::sameAction(*action, *actual) &&
        goal_workspace_search_detail::sameAction(*action, receipt.receipt.action) &&
        receipt.receipt.scopeSha256 == request.scopeSha256 &&
        goal_workspace_search_detail::validDigest(receipt.receipt.resultSha256);
}

// Step validation checks the envelope. The owner also compares the previous receipt to the one
// actually accepted for the preceding step and freezes receipt/body digests before generating.
inline bool validGoalWorkspaceSearchStep(const GoalWorkspaceSearchRequest& request, const GoalWorkspaceSearchStep& step)
{
    if (!validGoalWorkspaceSearchRequest(request) || !sameGoalControlScope(request.scope, step.scope) ||
        step.number < 1 || step.number > maxGoalControlSteps) return false;
    if (step.number == 1) return !step.previous;
    if (!step.previous) return false;
    if (const auto* control = std::get_if<GoalControlReceipt>(&*step.previous)) {
        return sameGoalControlScope(request.scope, control->call.scope) && control->call.step == step.number - 1 &&
            validGoalControlReceipt(control->call, *control);
    }
    const auto& search = std::get<GoalWorkspaceSearchReceipt>(*step.previous);
    return search.invocation.call.step == step.number - 1 &&
        validGoalWorkspaceSearchReceipt(request, search.invocation, search);
}

struct GoalWorkspaceSearchOffers {
    bool read = false, search = false, pause = false;
};

inline GoalWorkspaceSearchOffers goalWorkspaceSearchOffers(const GoalWorkspaceSearchRequest& request,
                                                           const GoalWorkspaceSearchStep& step)
{
    if (!validGoalWorkspaceSearchStep(request, step) || step.number == maxGoalControlSteps) return {};
    if (step.number == 1) return {true, true, true};
    if (const auto* control = std::get_if<GoalControlReceipt>(&*step.previous))
        return control->call.action == GoalControlAction::ReadCurrent ? GoalWorkspaceSearchOffers{false, true, true} :
                                                                        GoalWorkspaceSearchOffers{};
    return {false, false, true};
}

inline bool validGoalWorkspaceSearchRoundResult(const GoalWorkspaceSearchRequest& request,
                                               const GoalWorkspaceSearchRoundResult& result)
{
    if (!validGoalWorkspaceSearchRequest(request) || !validGoalControlRoundResult(request.scope, result.goal)) return false;
    if (!result.search) return true;
    const auto& search = *result.search;
    if (!validGoalWorkspaceSearchReceipt(request, search.invocation, search)) return false;
    return !result.goal.pause || (search.invocation.call.step == 1 && result.goal.pause->step == 2 &&
                                  search.invocation.call.modelCallId != result.goal.pause->modelCallId);
}

class GoalWorkspaceSearchRoundPort {
public:
    virtual ~GoalWorkspaceSearchRoundPort() = default;
    // The Agent runs one authorized Wuwe round and returns the exact accepted receipts.
    virtual Task run(GoalWorkspaceSearchRequest, plugin_runtime::CancellationToken,
                     std::shared_ptr<GoalWorkspaceSearchRoundResult>) = 0;
};

class GoalWorkspaceSearchModelPort {
public:
    virtual ~GoalWorkspaceSearchModelPort() = default;
    virtual Task generate(GoalWorkspaceSearchStep, plugin_runtime::CancellationToken,
                          std::shared_ptr<GoalWorkspaceSearchStepReply>) = 0;
    virtual Task invokeTool(GoalControlCall, plugin_runtime::CancellationToken, std::shared_ptr<GoalControlReceipt>) = 0;
    // The owner verifies the original call, then awaits the Harness-owned approval and Files result.
    // Continue only after both the exact receipt is accepted and the Harness task succeeds under current authorization.
    // Denial, cancellation and stale approval stop the round and leave the output untouched.
    virtual Task search(GoalWorkspaceSearchInvocation, plugin_runtime::CancellationToken,
                        std::shared_ptr<GoalWorkspaceSearchReceipt>) = 0;
};

} // namespace loom_ai::ports
