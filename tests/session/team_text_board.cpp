#include "team_text_board_connection.hpp"
#include <plugin_runtime/kernel.hpp>
#include <plugin_runtime/qt/scheduler.hpp>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {
namespace pr = plugin_runtime;
using namespace loom_ai;
using namespace loom_ai::ports;
using Snapshot = TeamTextBoardConnection::Snapshot;

void verify(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

template<class Predicate> void until(TeamTextBoardConnection& board, Predicate ready, const char* message)
{
    QElapsedTimer deadline;
    deadline.start();
    while (!ready() && deadline.elapsed() < 4500) {
        board.poll();
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    verify(ready(), message);
}

TeamTextIdentity identity(const QString& run)
{
    TeamTextIdentity result{{"history", "conversation-" + run, "workspace", "task-" + run, run}, teamTextDefinitionId,
        skillPresetId("loom.summary", "1.0.0", QString(64, QLatin1Char('a')), "Summarize the original prompt."),
        teamTextInputDigest("Original prompt"), {}};
    result.modelBindingSha256 = teamTextModelBindingDigest(result, "vllm", "local-model", "http://127.0.0.1:8000/v1/chat/completions");
    verify(validTeamTextIdentity(result), "invalid fixture identity");
    return result;
}

TeamTextBoardSnapshot snapshot(const TeamTextIdentity& parent, TeamTextBoardSource source = TeamTextBoardSource::Live)
{
    TeamTextBoardSnapshot result{parent, source, {}};
    for (auto role : {TeamTextRole::Reviewer, TeamTextRole::Summarizer}) {
        const auto state = source == TeamTextBoardSource::Receipt || role == TeamTextRole::Summarizer
            ? WorkflowStatus::Completed : WorkflowStatus::Running;
        result.roles.append({{parent, role, teamTextChildId(parent, role)}, {teamTextRoleId(role), teamTextRoleId(role), state}});
    }
    return result;
}

class Provider final : public TeamTextBoardPort {
public:
    struct Call {
        TeamTextIdentity selected;
        pr::CancellationToken stop;
        std::shared_ptr<Snapshot> output;
        pr::Promise<void> reply;
    };
    Task inspect(TeamTextIdentity selected, pr::CancellationToken stop, std::shared_ptr<Snapshot> output) override
    {
        calls.push_back({std::move(selected), std::move(stop), std::move(output), {}});
        return calls.back().reply.task();
    }
    void reply(Snapshot output)
    {
        *calls.back().output = std::move(output);
        calls.back().reply.resolve();
    }
    std::vector<Call> calls;
};

void run()
{
    auto first = std::make_shared<Provider>();
    auto second = std::make_shared<Provider>();
    pr::Kernel oldKernel(std::make_shared<pr::qt::QtScheduler>());
    pr::Kernel newKernel(std::make_shared<pr::qt::QtScheduler>());
    auto oldRegistry = oldKernel.services();
    auto newRegistry = newKernel.services();
    auto oldStage = oldRegistry.stage<TeamTextBoardPort>({teamTextBoardKey}, first).value();
    auto newStage = newRegistry.stage<TeamTextBoardPort>({teamTextBoardKey}, second).value();
    verify(oldStage.publish().hasValue() && newStage.publish().hasValue(), "could not publish fixtures");

    TeamTextBoardConnection board;
    pr::CancellationSource oldMount, newMount;
    board.attach(oldRegistry.find<TeamTextBoardPort>({teamTextBoardKey}).value(), oldMount.token());
    board.poll();
    verify(first->calls.empty(), "a page without a selected Run queried Agent");

    const auto original = identity("original");
    const auto replacement = identity("replacement");
    std::vector<Snapshot> firstView, secondView;
    board.select(original, true, [&](const Snapshot& value) { firstView.push_back(value); });
    until(board, [&] { return first->calls.size() == 1; }, "the first selected Run was not queried");
    const auto update = [&](const Snapshot& value) { secondView.push_back(value); };
    board.select(replacement, true, update);
    board.poll();
    verify(first->calls.size() == 1 && first->calls.front().stop.isCancellationRequested() && board.busy(),
           "a replaced selection did not wait for its cancelled query to drain");
    first->reply(snapshot(original));
    until(board, [&] { return first->calls.size() == 2; }, "a replacement selection did not start after drain");
    verify(firstView.empty() && secondView.empty() && sameTeamTextIdentity(first->calls.back().selected, replacement),
           "a previously selected Run delivered stale results");
    first->reply(snapshot(replacement));
    until(board, [&] { return secondView.size() == 1; }, "the current snapshot was not published");
    verify(first->calls.size() == 2 && secondView.back() && secondView.back()->roles[0].member.status == WorkflowStatus::Running,
           "live progress or query cadence changed");
    until(board, [&] { return first->calls.size() == 3; }, "the live scope did not refresh");
    first->reply(snapshot(replacement));
    until(board, [&] { return !board.busy(); }, "the identical snapshot did not settle");
    verify(secondView.size() == 1, "an identical snapshot triggered a redundant delivery");

    until(board, [&] { return first->calls.size() == 4; }, "the deadline test never dispatched");
    until(board, [&] { return first->calls.back().stop.isCancellationRequested(); }, "the query deadline did not cancel an unresponsive provider");
    verify(secondView.size() == 2 && !secondView.back() && board.busy(), "a timeout retained stale progress or freed its request slot prematurely");

    oldMount.requestCancel();
    board.poll();
    verify(!board.available(), "the cancelled binding remained available");
    board.attach(newRegistry.find<TeamTextBoardPort>({teamTextBoardKey}).value(), newMount.token());
    board.select(replacement, false, update);
    board.poll();
    verify(second->calls.empty(), "a new binding overlapped the draining old call");
    first->reply(snapshot(replacement));
    until(board, [&] { return second->calls.size() == 1; }, "the new binding did not query the selected terminal Run");
    auto malformed = snapshot(replacement, TeamTextBoardSource::Receipt);
    malformed.roles[1].child.childId = QStringLiteral("foreign-child");
    second->reply(malformed);
    until(board, [&] { return !board.busy(); }, "the malformed cold snapshot never settled");
    verify(secondView.size() == 2, "a previous binding or malformed receipt delivered progress");

    board.select(original, false, update);
    until(board, [&] { return second->calls.size() == 2; }, "the newly selected terminal Run was not queried");
    second->reply(snapshot(original, TeamTextBoardSource::Receipt));
    until(board, [&] { return secondView.size() == 3; }, "the correct cold receipt was not published");
    verify(secondView.back() && secondView.back()->source == TeamTextBoardSource::Receipt,
           "the cold receipt lost its source");
    QElapsedTimer cold;
    cold.start();
    until(board, [&] { return cold.elapsed() >= 280; }, "test timer did not elapse");
    verify(second->calls.size() == 2, "a cold receipt was polled repeatedly");
    board.select({}, false, {});
    board.poll();
    verify(secondView.size() == 4 && !secondView.back() && second->calls.size() == 2,
           "closing the result left a visible snapshot or queried Agent again");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { run(); }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
