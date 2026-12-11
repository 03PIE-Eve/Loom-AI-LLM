#include <loom_ai/goal_control.hpp>

#include <QJsonObject>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace p = loom_ai::ports;
namespace pr = plugin_runtime;
using Action = p::GoalControlAction;
using Scope = p::GoalControlScope;
using Call = p::GoalControlCall;
using Receipt = p::GoalControlReceipt;
using Step = p::GoalControlStep;
using Reply = p::GoalControlStepReply;
using RoundResult = p::GoalControlRoundResult;
using Cancel = pr::CancellationToken;

namespace {

#define CHECK(expression) do { if (!(expression)) throw std::runtime_error(#expression); } while (false)

static_assert(std::is_same_v<Reply, std::variant<p::GoalRoundReply, Call>>);
static_assert(std::string_view(p::goalControlRoundKey) == "loom.ai.agent.goal-control.v1");
static_assert(std::string_view(p::goalControlModelKey) == "loom.ai.model.goal-control.v1");
static_assert(std::string_view(p::goalControlRoundKey) != p::goalRoundKey);
static_assert(std::string_view(p::goalControlModelKey) != p::goalModelKey);
static_assert(p::maxGoalControlSteps == 3);
static_assert(std::is_same_v<decltype(&p::GoalControlRoundPort::run),
    p::Task (p::GoalControlRoundPort::*)(Scope, Cancel, std::shared_ptr<RoundResult>)>);
static_assert(std::is_same_v<decltype(&p::GoalControlModelPort::generate),
    p::Task (p::GoalControlModelPort::*)(Step, Cancel, std::shared_ptr<Reply>)>);
static_assert(std::is_same_v<decltype(&p::GoalControlModelPort::invokeTool),
    p::Task (p::GoalControlModelPort::*)(Call, Cancel, std::shared_ptr<Receipt>)>);
static_assert(!std::is_base_of_v<p::GoalRoundPort, p::GoalControlRoundPort>);
static_assert(!std::is_base_of_v<p::GoalModelPort, p::GoalControlModelPort>);

const auto approvedObjective = QStringLiteral("核对已允许的目标\n只读取当前轮次信息");

Scope owner()
{
    return {"origin-history", "original-conversation", "actual-workspace", "persisted-attempt", {"original-run", "current-goal", 7, 2}};
}

Call readCall(const Scope& selected)
{
    return {selected, 1, "call_current_Goal", Action::ReadCurrent};
}

Call pauseCall(const Scope& selected, int step = 2)
{
    return {selected, step, "call_pause_Goal", Action::ProposePause};
}

Receipt readReceipt(const Scope& selected)
{
    return {readCall(selected), p::GoalControlSnapshot{approvedObjective, 12}};
}

Receipt pauseReceipt(const Scope& selected, int step = 2)
{
    return {pauseCall(selected, step), {}};
}

p::GoalRoundReply finalReport()
{
    return {QStringLiteral("本轮保留原报告。"), p::GoalDisposition::Continue};
}

void scope()
{
    const auto current = owner();
    CHECK(p::validGoalControlScope(current));
    CHECK(p::sameGoalControlScope(current, owner()));
    const auto initial = readCall(current);

    for (auto field : {&Scope::historyId, &Scope::conversationId, &Scope::workspaceId, &Scope::attemptId}) {
        auto changed = current;
        changed.*field = "another-id";
        CHECK(p::validGoalControlScope(changed));
        CHECK(!p::sameGoalControlScope(current, changed));
        CHECK(!p::validGoalControlCall(changed, initial));
        changed.*field = "  malformed  ";
        CHECK(!p::validGoalControlScope(changed));
    }
    auto defaultWorkspace = current;
    defaultWorkspace.workspaceId.clear();
    CHECK(p::validGoalControlScope(defaultWorkspace));
    CHECK(!p::validGoalControlCall(defaultWorkspace, initial));
    for (auto field : {&p::GoalRoundId::runId, &p::GoalRoundId::goalId}) {
        auto changed = current;
        changed.round.*field = "another-id";
        CHECK(p::validGoalControlScope(changed));
        CHECK(!p::sameGoalControlScope(current, changed));
        CHECK(!p::validGoalControlCall(changed, initial));
        changed.round.*field = QString(QChar(ushort(0xd800)));
        CHECK(!p::validGoalControlScope(changed));
    }
    auto changed = current;
    ++changed.round.revision;
    CHECK(!p::validGoalControlCall(changed, initial));
    changed.round.revision = 0;
    CHECK(!p::validGoalControlScope(changed));
    changed.round.revision = quint64(std::numeric_limits<qint64>::max()) + 1;
    CHECK(!p::validGoalControlScope(changed));
    changed = current;
    ++changed.round.number;
    CHECK(!p::validGoalControlCall(changed, initial));
    changed.round.number = p::maxGoalRounds + 1;
    CHECK(!p::validGoalControlScope(changed));
}

void wire()
{
    const auto current = owner();
    CHECK(std::string_view(p::goalControlToolName(Action::ReadCurrent)) == "get_current_goal");
    CHECK(std::string_view(p::goalControlToolName(Action::ProposePause)) == "propose_goal_pause");
    CHECK(p::goalControlToolName(static_cast<Action>(77)) == nullptr);
    CHECK(p::validGoalControlCall(current, readCall(current)));
    CHECK(p::validGoalControlCall(current, pauseCall(current, 1)));
    CHECK(p::validGoalControlCall(current, pauseCall(current, 2)));
    CHECK(!p::validGoalControlCall(current, pauseCall(current, 3)));
    auto changed = readCall(current);
    changed.step = 2;
    CHECK(!p::validGoalControlCall(current, changed));
    changed = readCall(current);
    changed.modelCallId = "call_current_goal";
    CHECK(p::validGoalControlCall(current, changed));
    CHECK(!p::sameGoalControlCall(changed, readCall(current)));
    changed.modelCallId.clear();
    CHECK(!p::validGoalControlCall(current, changed));
    changed = readCall(current);
    changed.modelCallId.append(QChar::Null);
    CHECK(!p::validGoalControlCall(current, changed));
    changed = readCall(current);
    changed.action = static_cast<Action>(77);
    CHECK(!p::validGoalControlCall(current, changed));
}

void receipt()
{
    const auto current = owner();
    const auto read = readReceipt(current);
    const auto pause = pauseReceipt(current);
    CHECK(p::validGoalControlReceipt(read.call, read));
    CHECK(p::validGoalControlReceipt(pause.call, pause));
    CHECK(!p::validGoalControlReceipt(read.call, pause));
    auto altered = read;
    altered.call.modelCallId = "same-action-wrong-wire-call";
    CHECK(!p::validGoalControlReceipt(read.call, altered));
    altered = read;
    altered.snapshot.reset();
    CHECK(!p::validGoalControlReceipt(read.call, altered));
    altered = read;
    altered.snapshot->objective = "  ";
    CHECK(!p::validGoalControlReceipt(read.call, altered));
    altered = read;
    altered.snapshot->roundLimit = p::maxGoalRounds + 1;
    CHECK(!p::validGoalControlReceipt(read.call, altered));
    altered = pause;
    altered.snapshot = read.snapshot;
    CHECK(!p::validGoalControlReceipt(pause.call, altered));
    CHECK(p::goalControlToolPayload(altered).isEmpty());

    const QJsonObject expectedRead{{"status", "running"}, {"objective", approvedObjective},
        {"round", current.round.number}, {"round_limit", 12}};
    const QJsonObject expectedPause{{"status", "proposed"}};
    // The echo stays in the local receipt. The model response carries only public fields.
    CHECK(p::goalControlToolPayload(read) == expectedRead);
    CHECK(p::goalControlToolPayload(pause) == expectedPause);
}

void sequence()
{
    const auto current = owner();
    CHECK(p::validGoalControlStep(current, {current, 1, {}}));
    CHECK(p::validGoalControlStep(current, {current, 2, readReceipt(current)}));
    CHECK(p::validGoalControlStep(current, {current, 2, pauseReceipt(current, 1)}));
    CHECK(p::validGoalControlStep(current, {current, 3, pauseReceipt(current)}));
    CHECK(!p::validGoalControlStep(current, {current, 1, readReceipt(current)}));
    CHECK(!p::validGoalControlStep(current, {current, 2, {}}));
    CHECK(!p::validGoalControlStep(current, {current, 2, pauseReceipt(current)}));
    CHECK(!p::validGoalControlStep(current, {current, 3, readReceipt(current)}));
    CHECK(!p::validGoalControlStep(current, {current, 4, pauseReceipt(current)}));
    auto other = current;
    ++other.round.revision;
    CHECK(!p::validGoalControlStep(current, {current, 2, readReceipt(other)}));
    CHECK(!p::validGoalControlStep(current, {other, 1, {}}));
}

void result()
{
    const auto current = owner();
    const auto report = finalReport();
    CHECK(p::validGoalControlRoundResult(current, {report, {}}));
    CHECK(p::validGoalControlRoundResult(current, {report, pauseCall(current, 1)}));
    CHECK(p::validGoalControlRoundResult(current, {report, pauseCall(current)}));
    CHECK(!p::validGoalControlRoundResult(current, {report, readCall(current)}));
    CHECK(!p::validGoalControlRoundResult(current, {report, pauseCall(current, 3)}));
    auto foreign = current;
    foreign.attemptId = "different-attempt";
    CHECK(!p::validGoalControlRoundResult(current, {report, pauseCall(foreign)}));
    auto changed = report;
    changed.disposition = static_cast<p::GoalDisposition>(93);
    CHECK(!p::validGoalControlRoundResult(current, {changed, {}}));
    changed = report;
    changed.report = " \n ";
    CHECK(!p::validGoalControlRoundResult(current, {changed, {}}));
}

p::Task refused()
{
    return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "control fixture rejected a stale or unauthorized packet"));
}

bool succeeded(const p::Task& task)
{
    const auto observed = task.tryResult();
    return observed && observed->hasValue();
}

class FakeModel final : public p::GoalControlModelPort {
public:
    p::Task generate(Step step, Cancel token, std::shared_ptr<Reply> output) override
    {
        if (token.isCancellationRequested() || !output || !p::validGoalControlStep(owner_, step) ||
            step.number != nextStep_ || pending_ ||
            (previous_ && (!step.previous || !p::sameGoalControlCall(previous_->call, step.previous->call) ||
                p::goalControlToolPayload(*previous_) != p::goalControlToolPayload(*step.previous)))) return refused();
        ++nextStep_;
        if (step.number == 3) {
            *output = finalReport();
        } else {
            pending_ = step.number == 1 ? readCall(owner_) : pauseCall(owner_);
            *output = *pending_;
        }
        return pr::completedTask();
    }

    p::Task invokeTool(Call call, Cancel token, std::shared_ptr<Receipt> output) override
    {
        if (token.isCancellationRequested() || !output || !pending_ ||
            !p::validGoalControlCall(owner_, call) || !p::sameGoalControlCall(*pending_, call)) return refused();
        const auto receipt = call.action == Action::ReadCurrent ? readReceipt(owner_) : pauseReceipt(owner_);
        CHECK(p::validGoalControlReceipt(call, receipt));
        pending_.reset();
        previous_ = receipt;
        ++acceptedTools_;
        *output = receipt;
        return pr::completedTask();
    }

    int acceptedTools() const { return acceptedTools_; }

private:
    const Scope owner_ = owner();
    std::optional<Call> pending_;
    std::optional<Receipt> previous_;
    int nextStep_ = 1;
    int acceptedTools_ = 0;
};

class FakeAgent final : public p::GoalControlRoundPort {
public:
    explicit FakeAgent(p::GoalControlModelPort& model) : model_(model) {}

    p::Task run(Scope scope, Cancel token, std::shared_ptr<RoundResult> output) override
    {
        if (token.isCancellationRequested() || !output || !p::validGoalControlScope(scope)) return refused();
        auto response = std::make_shared<Reply>();
        auto receipt = std::make_shared<Receipt>();
        std::optional<Receipt> previous;
        std::optional<Call> proposal;
        for (int number = 1; number <= p::maxGoalControlSteps; ++number) {
            if (!succeeded(model_.generate({scope, number, previous}, token, response))) return refused();
            if (const auto* report = std::get_if<p::GoalRoundReply>(response.get())) {
                RoundResult result{*report, proposal};
                if (!p::validGoalControlRoundResult(scope, result)) return refused();
                *output = std::move(result);
                return pr::completedTask();
            }
            const auto& call = std::get<Call>(*response);
            if (call.step != number || !p::validGoalControlCall(scope, call) ||
                !succeeded(model_.invokeTool(call, token, receipt)) || !p::validGoalControlReceipt(call, *receipt)) return refused();
            previous = *receipt;
            if (call.action == Action::ProposePause) proposal = call;
        }
        return refused();
    }

private:
    p::GoalControlModelPort& model_;
};

void fakeOwner()
{
    FakeModel model;
    FakeAgent agent(model);
    p::GoalControlRoundPort& port = agent;
    auto sentinel = std::make_shared<RoundResult>(RoundResult{{"untouched", p::GoalDisposition::Blocked}, {}});
    pr::CancellationSource stop;
    stop.requestCancel();
    CHECK(!succeeded(port.run(owner(), stop.token(), sentinel)));
    CHECK(model.acceptedTools() == 0 && sentinel->reply.report == "untouched");
    auto wrongAttempt = owner();
    wrongAttempt.attemptId = "bad-attempt";
    CHECK(!succeeded(port.run(wrongAttempt, {}, sentinel)));
    CHECK(model.acceptedTools() == 0 && sentinel->reply.report == "untouched");

    CHECK(succeeded(port.run(owner(), {}, sentinel)));
    CHECK(model.acceptedTools() == 2 && sentinel->reply.report == finalReport().report);
    CHECK(sentinel->pause && p::sameGoalControlCall(*sentinel->pause, pauseCall(owner())));
    auto seen = std::make_shared<Receipt>(readReceipt(owner()));
    CHECK(!succeeded(model.invokeTool(*sentinel->pause, {}, seen)));
    CHECK(model.acceptedTools() == 2 && p::sameGoalControlCall(seen->call, readCall(owner())));
    CHECK(!succeeded(port.run(owner(), {}, sentinel)));
    CHECK(model.acceptedTools() == 2 && sentinel->pause && sentinel->reply.report == finalReport().report);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try {
        const std::string_view name(argv[1]);
        if (name == "scope") scope();
        else if (name == "wire") wire();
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
