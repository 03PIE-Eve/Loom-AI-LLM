#include <loom_ai/goal_workspace_search.hpp>

#include <QCryptographicHash>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace p = loom_ai::ports;
namespace pr = plugin_runtime;
using Request = p::GoalWorkspaceSearchRequest;
using Call = p::GoalWorkspaceSearchCall;
using Invocation = p::GoalWorkspaceSearchInvocation;
using Receipt = p::GoalWorkspaceSearchReceipt;
using Step = p::GoalWorkspaceSearchStep;
using Reply = p::GoalWorkspaceSearchStepReply;
using RoundResult = p::GoalWorkspaceSearchRoundResult;
using Previous = decltype(Step{}.previous)::value_type;
using Cancel = pr::CancellationToken;

namespace {

#define CHECK(expression) do { if (!(expression)) throw std::runtime_error(#expression); } while (false)

static_assert(std::is_same_v<Previous, std::variant<p::GoalControlReceipt, Receipt>>);
static_assert(std::is_same_v<Reply, std::variant<p::GoalRoundReply, p::GoalControlCall, Call>>);
static_assert(std::string_view(p::goalWorkspaceSearchRoundKey) == "loom.ai.agent.goal-workspace-search.v1");
static_assert(std::string_view(p::goalWorkspaceSearchModelKey) == "loom.ai.model.goal-workspace-search.v1");
static_assert(std::string_view(p::goalWorkspaceSearchRoundKey) != p::goalControlRoundKey);
static_assert(std::string_view(p::goalWorkspaceSearchModelKey) != p::goalControlModelKey);
static_assert(std::is_same_v<decltype(&p::GoalWorkspaceSearchRoundPort::run),
    p::Task (p::GoalWorkspaceSearchRoundPort::*)(Request, Cancel, std::shared_ptr<RoundResult>)>);
static_assert(std::is_same_v<decltype(&p::GoalWorkspaceSearchModelPort::generate),
    p::Task (p::GoalWorkspaceSearchModelPort::*)(Step, Cancel, std::shared_ptr<Reply>)>);
static_assert(std::is_same_v<decltype(&p::GoalWorkspaceSearchModelPort::invokeTool),
    p::Task (p::GoalWorkspaceSearchModelPort::*)(p::GoalControlCall, Cancel, std::shared_ptr<p::GoalControlReceipt>)>);
static_assert(std::is_same_v<decltype(&p::GoalWorkspaceSearchModelPort::search),
    p::Task (p::GoalWorkspaceSearchModelPort::*)(Invocation, Cancel, std::shared_ptr<Receipt>)>);
static_assert(!std::is_base_of_v<p::GoalControlRoundPort, p::GoalWorkspaceSearchRoundPort>);
static_assert(!std::is_base_of_v<p::GoalControlModelPort, p::GoalWorkspaceSearchModelPort>);

Request owner()
{
    const p::WorkspaceSearchScope searchScope{"authorized-workspace", {"C:/project", "root-identity"}, "reports"};
    return {{"history", "conversation", searchScope.workspaceId, "attempt", {"run", "goal", 7, 2}},
            "search-generation", p::workspaceSearchScopeDigest(searchScope)};
}

Call searchCall(const Request& request, int step = 1)
{
    return {request.scope, step, "provider/Search.01", QStringLiteral("  星图 [literal]  ")};
}

Invocation invocationFor(const Call& call)
{
    return {call, QStringLiteral("step-%1-action-1").arg(call.step)};
}

Receipt searchReceipt(const Request& request, int step = 1)
{
    const auto invocation = invocationFor(searchCall(request, step));
    const auto action = p::goalWorkspaceSearchAction(request, invocation);
    CHECK(action);
    const auto body = p::workspaceSearchToolBody({});
    return {invocation, {*action, request.scopeSha256, QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex()}};
}

p::GoalControlReceipt readReceipt(const Request& request)
{
    return {{request.scope, 1, "provider/Read.01", p::GoalControlAction::ReadCurrent},
            p::GoalControlSnapshot{QStringLiteral("核对当前目标"), 5}};
}

p::GoalControlReceipt pauseReceipt(const Request& request, int step = 2)
{
    return {{request.scope, step, "provider/Pause.01", p::GoalControlAction::ProposePause}, {}};
}

p::GoalRoundReply report()
{
    return {QStringLiteral("已检索获准的范围。"), p::GoalDisposition::Continue};
}

void scope()
{
    const auto request = owner();
    const auto call = searchCall(request);
    CHECK(p::validGoalWorkspaceSearchRequest(request));
    CHECK(p::validGoalWorkspaceSearchCall(request, call));
    CHECK(p::validGoalWorkspaceSearchCall(request, searchCall(request, 2)));
    CHECK(!p::validGoalWorkspaceSearchCall(request, searchCall(request, 0)));
    CHECK(!p::validGoalWorkspaceSearchCall(request, searchCall(request, 3)));

    using Scope = p::GoalControlScope;
    for (auto field : {&Scope::historyId, &Scope::conversationId, &Scope::workspaceId, &Scope::attemptId}) {
        auto foreign = request;
        foreign.scope.*field = "another-id";
        CHECK(p::validGoalWorkspaceSearchRequest(foreign));
        CHECK(!p::validGoalWorkspaceSearchCall(foreign, call));
        CHECK(!p::validGoalWorkspaceSearchCall(request, searchCall(foreign)));
    }
    for (auto field : {&p::GoalRoundId::runId, &p::GoalRoundId::goalId}) {
        auto foreign = request;
        foreign.scope.round.*field = "another-id";
        CHECK(!p::validGoalWorkspaceSearchCall(request, searchCall(foreign)));
    }
    auto foreign = request;
    ++foreign.scope.round.revision;
    CHECK(!p::validGoalWorkspaceSearchCall(request, searchCall(foreign)));
    foreign = request;
    ++foreign.scope.round.number;
    CHECK(!p::validGoalWorkspaceSearchCall(request, searchCall(foreign)));
    foreign = request;
    foreign.scope.workspaceId.clear();
    CHECK(p::validGoalControlScope(foreign.scope));
    CHECK(!p::validGoalWorkspaceSearchRequest(foreign));

    for (const auto& digest : {QByteArray{}, QByteArray(63, 'a'), QByteArray(64, 'g')}) {
        auto broken = request;
        broken.scopeSha256 = digest;
        CHECK(!p::validGoalWorkspaceSearchRequest(broken));
    }
    foreign = request;
    foreign.generation.clear();
    CHECK(!p::validGoalWorkspaceSearchRequest(foreign));
    auto malformed = call;
    malformed.modelCallId.append(QChar::Null);
    CHECK(!p::validGoalWorkspaceSearchCall(request, malformed));
    for (const auto& query : {QString{}, QStringLiteral("  "), QStringLiteral("one\rtwo"), QStringLiteral("one\ntwo"),
                              QStringLiteral("one\u2028two"), QStringLiteral("one\u2029two"),
                              QString(161, 'a'), QString(QChar::Null), QString(QChar(ushort(0xd800)))}) {
        malformed = call;
        malformed.query = query;
        CHECK(!p::validGoalWorkspaceSearchCall(request, malformed));
    }
    malformed = call;
    malformed.query = QString(160, 'a');
    CHECK(p::validGoalWorkspaceSearchCall(request, malformed));
}

void receipt()
{
    const auto request = owner();
    const auto canonical = searchReceipt(request);
    const auto& invocation = canonical.invocation;
    const auto action = p::goalWorkspaceSearchAction(request, invocation);
    CHECK(action && action->runId == request.scope.round.runId && action->actionId == invocation.actionId &&
          action->wireCallId == invocation.call.modelCallId && action->generation == request.generation &&
          action->query == invocation.call.query);
    CHECK(p::validGoalWorkspaceSearchReceipt(request, invocation, canonical));

    auto wrongInvocation = invocation;
    wrongInvocation.actionId.clear();
    CHECK(!p::goalWorkspaceSearchAction(request, wrongInvocation));
    wrongInvocation = invocation;
    wrongInvocation.call.modelCallId.chop(1);
    CHECK(!p::validGoalWorkspaceSearchReceipt(request, wrongInvocation, canonical));
    wrongInvocation = invocation;
    wrongInvocation.call.query = invocation.call.query.trimmed();
    CHECK(!p::validGoalWorkspaceSearchReceipt(request, wrongInvocation, canonical));

    using Action = p::WorkspaceSearchAction;
    for (auto field : {&Action::runId, &Action::actionId, &Action::wireCallId, &Action::generation, &Action::query}) {
        auto altered = canonical;
        altered.receipt.action.*field += " changed";
        CHECK(!p::validGoalWorkspaceSearchReceipt(request, invocation, altered));
    }
    auto altered = canonical;
    altered.invocation.call.scope.attemptId += "-foreign";
    CHECK(!p::validGoalWorkspaceSearchReceipt(request, invocation, altered));
    altered = canonical;
    ++altered.invocation.call.step;
    CHECK(!p::validGoalWorkspaceSearchReceipt(request, invocation, altered));
    altered = canonical;
    altered.receipt.scopeSha256 = QByteArray(64, 'a');
    CHECK(!p::validGoalWorkspaceSearchReceipt(request, invocation, altered));
    altered = canonical;
    altered.receipt.resultSha256 = QByteArray(64, 'g');
    CHECK(!p::validGoalWorkspaceSearchReceipt(request, invocation, altered));
    auto revoked = request;
    revoked.generation += "-replacement";
    CHECK(!p::validGoalWorkspaceSearchReceipt(revoked, invocation, canonical));
}

void expectOffers(const Request& request, const Step& step, bool read, bool search, bool pause)
{
    CHECK(p::validGoalWorkspaceSearchStep(request, step));
    const auto offered = p::goalWorkspaceSearchOffers(request, step);
    CHECK(offered.read == read && offered.search == search && offered.pause == pause);
}

void sequence()
{
    const auto request = owner();
    const auto& scope = request.scope;
    const auto read = readReceipt(request);
    const auto searchFirst = searchReceipt(request);
    const auto searchSecond = searchReceipt(request, 2);
    const auto pauseFirst = pauseReceipt(request, 1);
    const auto pauseSecond = pauseReceipt(request);
    expectOffers(request, {scope, 1, {}}, true, true, true);
    expectOffers(request, {scope, 2, read}, false, true, true);
    expectOffers(request, {scope, 2, searchFirst}, false, false, true);
    expectOffers(request, {scope, 2, pauseFirst}, false, false, false);
    expectOffers(request, {scope, 3, searchSecond}, false, false, false);
    expectOffers(request, {scope, 3, pauseSecond}, false, false, false);
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 1, searchFirst}));
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 2, {}}));
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 2, searchSecond}));
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 3, searchFirst}));
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 3, read}));
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 4, pauseSecond}));
    auto foreign = request;
    foreign.scope.workspaceId += "-other";
    CHECK(!p::validGoalWorkspaceSearchStep(request, {foreign.scope, 1, {}}));
    CHECK(!p::validGoalWorkspaceSearchStep(request, {scope, 2, searchReceipt(foreign)}));
}

void result()
{
    const auto request = owner();
    const auto search = searchReceipt(request);
    const auto pause = pauseReceipt(request).call;
    CHECK(p::validGoalWorkspaceSearchRoundResult(request, {{report(), {}}, {}}));
    CHECK(p::validGoalWorkspaceSearchRoundResult(request, {{report(), pause}, {}}));
    CHECK(p::validGoalWorkspaceSearchRoundResult(request, {{report(), {}}, searchReceipt(request, 2)}));
    CHECK(p::validGoalWorkspaceSearchRoundResult(request, {{report(), pause}, search}));
    CHECK(!p::validGoalWorkspaceSearchRoundResult(request, {{report(), pause}, searchReceipt(request, 2)}));
    CHECK(!p::validGoalWorkspaceSearchRoundResult(request, {{report(), pauseReceipt(request, 1).call}, searchReceipt(request, 2)}));
    auto duplicate = pause;
    duplicate.modelCallId = search.invocation.call.modelCallId;
    CHECK(!p::validGoalWorkspaceSearchRoundResult(request, {{report(), duplicate}, search}));
    auto broken = search;
    broken.receipt.action.generation += "-replacement";
    CHECK(!p::validGoalWorkspaceSearchRoundResult(request, {{report(), pause}, broken}));
    auto foreign = request;
    ++foreign.scope.round.revision;
    CHECK(!p::validGoalWorkspaceSearchRoundResult(request, {{report(), pause}, searchReceipt(foreign)}));
    CHECK(!p::validGoalWorkspaceSearchRoundResult(request, {{{" ", p::GoalDisposition::Continue}, pause}, search}));
}

p::Task refused()
{
    return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Fixture rejected an unauthorized goal search"));
}

bool succeeded(const p::Task& task)
{
    const auto result = task.tryResult();
    return result && result->hasValue();
}

class FakeModel final : public p::GoalWorkspaceSearchModelPort {
public:
    FakeModel(bool readFirst, bool approve) : readFirst_(readFirst), approve_(approve) {}

    p::Task generate(Step step, Cancel token, std::shared_ptr<Reply> output) override
    {
        if (token.isCancellationRequested() || !output || pending_ || step.number != nextStep_ ||
            !p::validGoalWorkspaceSearchStep(request_, step) || !samePrevious(step.previous)) return refused();
        const auto offered = p::goalWorkspaceSearchOffers(request_, step);
        if (step.number == (readFirst_ ? 2 : 1)) {
            CHECK(offered.search);
            pending_ = searchCall(request_, step.number);
        } else if (step.number == 1) {
            CHECK(offered.read);
            pending_ = readReceipt(request_).call;
        } else if (step.number == 2) {
            CHECK(offered.pause);
            pending_ = pauseReceipt(request_).call;
        } else {
            CHECK(!offered.search && !offered.read && !offered.pause);
        }
        *output = pending_.value_or(report());
        ++nextStep_;
        return pr::completedTask();
    }

    p::Task invokeTool(p::GoalControlCall call, Cancel token, std::shared_ptr<p::GoalControlReceipt> output) override
    {
        const auto issued = pending_ ? std::get_if<p::GoalControlCall>(&*pending_) : nullptr;
        if (!output || token.isCancellationRequested() || !issued || !p::sameGoalControlCall(*issued, call)) return refused();
        const auto result = call.action == p::GoalControlAction::ReadCurrent ? readReceipt(request_) : pauseReceipt(request_);
        CHECK(p::validGoalControlReceipt(call, result));
        previous_ = result;
        pending_.reset();
        *output = result;
        return pr::completedTask();
    }

    p::Task search(Invocation invocation, Cancel token, std::shared_ptr<Receipt> output) override
    {
        const auto issued = pending_ ? std::get_if<Call>(&*pending_) : nullptr;
        if (!output || !approve_ || token.isCancellationRequested() || !issued || searchDispatches != 0) return refused();
        const auto accepted = searchReceipt(request_, issued->step);
        if (!p::validGoalWorkspaceSearchReceipt(request_, invocation, accepted)) return refused();
        ++searchDispatches;
        previous_ = accepted;
        pending_.reset();
        *output = accepted;
        return pr::completedTask();
    }

    int searchDispatches = 0;

private:
    bool samePrevious(const std::optional<Previous>& requested) const
    {
        if (!previous_ || !requested) return !previous_ && !requested;
        if (const auto accepted = std::get_if<Receipt>(&*previous_)) {
            const auto receipt = std::get_if<Receipt>(&*requested);
            return receipt && p::validGoalWorkspaceSearchReceipt(request_, accepted->invocation, *receipt) &&
                accepted->receipt.resultSha256 == receipt->receipt.resultSha256;
        }
        const auto& accepted = std::get<p::GoalControlReceipt>(*previous_);
        const auto receipt = std::get_if<p::GoalControlReceipt>(&*requested);
        return receipt && p::sameGoalControlCall(accepted.call, receipt->call) &&
            p::goalControlToolPayload(accepted) == p::goalControlToolPayload(*receipt);
    }

    const Request request_ = owner();
    const bool readFirst_, approve_;
    int nextStep_ = 1;
    std::optional<Reply> pending_;
    std::optional<Previous> previous_;
};

class FakeAgent final : public p::GoalWorkspaceSearchRoundPort {
public:
    explicit FakeAgent(p::GoalWorkspaceSearchModelPort& model) : model_(model) {}

    p::Task run(Request request, Cancel token, std::shared_ptr<RoundResult> output) override
    {
        if (!output || token.isCancellationRequested() || !p::validGoalWorkspaceSearchRequest(request)) return refused();
        RoundResult result;
        std::optional<Previous> previous;
        auto reply = std::make_shared<Reply>();
        for (int number = 1; number <= p::maxGoalControlSteps; ++number) {
            const Step step{request.scope, number, previous};
            if (!succeeded(model_.generate(step, token, reply))) return refused();
            const auto offered = p::goalWorkspaceSearchOffers(request, step);
            if (const auto finalReport = std::get_if<p::GoalRoundReply>(reply.get())) {
                result.goal.reply = *finalReport;
                if (!p::validGoalWorkspaceSearchRoundResult(request, result)) return refused();
                *output = std::move(result);
                return pr::completedTask();
            }
            if (const auto call = std::get_if<Call>(reply.get())) {
                const auto invocation = invocationFor(*call);
                auto receipt = std::make_shared<Receipt>();
                if (!offered.search || result.search || call->step != number || !p::validGoalWorkspaceSearchCall(request, *call) ||
                    !succeeded(model_.search(invocation, token, receipt)) ||
                    !p::validGoalWorkspaceSearchReceipt(request, invocation, *receipt)) return refused();
                result.search = *receipt;
                previous = *receipt;
            } else {
                const auto& control = std::get<p::GoalControlCall>(*reply);
                auto receipt = std::make_shared<p::GoalControlReceipt>();
                if (!p::validGoalControlCall(request.scope, control) || control.step != number ||
                    !(control.action == p::GoalControlAction::ReadCurrent ? offered.read : offered.pause) ||
                    !succeeded(model_.invokeTool(control, token, receipt)) || !p::validGoalControlReceipt(control, *receipt)) return refused();
                if (control.action == p::GoalControlAction::ProposePause) result.goal.pause = control;
                previous = *receipt;
            }
        }
        return refused();
    }

private:
    p::GoalWorkspaceSearchModelPort& model_;
};

void fakeOwner()
{
    const auto request = owner();
    auto output = std::make_shared<RoundResult>(RoundResult{{{"untouched", p::GoalDisposition::Blocked}, {}}, {}});
    pr::CancellationSource stop;
    stop.requestCancel();
    FakeModel denied(false, false);
    FakeAgent denies(denied);
    CHECK(!succeeded(denies.run(request, stop.token(), output)));
    auto foreign = request;
    foreign.scope.attemptId += "-foreign";
    CHECK(!succeeded(denies.run(foreign, {}, output)));
    CHECK(!succeeded(denies.run(request, {}, output)));
    CHECK(denied.searchDispatches == 0 && output->goal.reply.report == "untouched" && !output->search && !output->goal.pause);

    for (bool readFirst : {true, false}) {
        FakeModel model(readFirst, true);
        FakeAgent agent(model);
        CHECK(succeeded(agent.run(request, {}, output)));
        CHECK(model.searchDispatches == 1 && output->goal.reply.report == report().report && output->search &&
              output->search->invocation.call.step == (readFirst ? 2 : 1) && output->goal.pause.has_value() == !readFirst);
        CHECK(!succeeded(agent.run(request, {}, output)));
        CHECK(model.searchDispatches == 1 && output->goal.reply.report == report().report);
    }

    FakeModel model(false, true);
    auto reply = std::make_shared<Reply>(report());
    CHECK(succeeded(model.generate({request.scope, 1, {}}, {}, reply)));
    CHECK(!succeeded(model.generate({request.scope, 1, {}}, {}, reply)));
    const auto invocation = invocationFor(std::get<Call>(*reply));
    auto untouched = searchReceipt(request, 2);
    auto receipt = std::make_shared<Receipt>(untouched);
    auto altered = invocation;
    altered.actionId += "-forged";
    CHECK(!succeeded(model.search(altered, {}, receipt)));
    altered = invocation;
    altered.call.modelCallId.chop(1);
    CHECK(!succeeded(model.search(altered, {}, receipt)));
    CHECK(!succeeded(model.search(invocation, stop.token(), receipt)));
    CHECK(model.searchDispatches == 0 && p::validGoalWorkspaceSearchReceipt(request, untouched.invocation, *receipt));
    CHECK(succeeded(model.search(invocation, {}, receipt)) && model.searchDispatches == 1);
    CHECK(!succeeded(model.search(invocation, {}, receipt)));
    auto changedDigest = *receipt;
    changedDigest.receipt.resultSha256 = QByteArray(64, 'f');
    CHECK(p::validGoalWorkspaceSearchReceipt(request, invocation, changedDigest));
    CHECK(!succeeded(model.generate({request.scope, 2, changedDigest}, {}, reply)));
    CHECK(succeeded(model.generate({request.scope, 2, *receipt}, {}, reply)) && model.searchDispatches == 1);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try {
        const std::string_view name(argv[1]);
        if (name == "scope") scope();
        else if (name == "receipt") receipt();
        else if (name == "sequence") sequence();
        else if (name == "result") result();
        else if (name == "fake_owner") fakeOwner();
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
