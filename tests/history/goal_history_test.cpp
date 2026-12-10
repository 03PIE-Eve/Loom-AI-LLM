#include "history_store.hpp"
#include "schema_fixture.hpp"
#include "../../src/context_scope.hpp"
#include <QDir>
#include <QTemporaryDir>
#include <sqlite3.h>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;
using ports::GoalDisposition;

namespace {
const QString provider = QStringLiteral("openai-compatible");
const QString model = QStringLiteral("synthetic-model");
const QString endpoint = QStringLiteral("http://127.0.0.1:8000/v1/chat/completions");
const QString alternate = QStringLiteral("http://127.0.0.1:8001/v1/chat/completions");

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Work> void rejected(Work execute, const char* message)
{
    try { execute(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error(message);
}

HistoryAdmission ordinary(HistoryStore& store, const QString& conversation, const QString& key)
{
    return store.submit({conversation, key, QStringLiteral("Ordinary conversation prompt"), provider, model, endpoint});
}

HistoryGoalAdmission run(HistoryStore& store, const HistoryGoal& goal, bool resume = false, const QString& url = endpoint)
{
    return store.submitGoalRound(goal, provider, model, url, resume);
}

bool complete(HistoryStore& store, const HistoryGoalAdmission& admission, const QString& report, GoalDisposition disposition)
{
    return store.finishGoalRound(admission.round, admission.admission.attemptId, HistoryOutcome::Completed, report, disposition);
}

void roundTransactionsAndIsolation()
{
    QTemporaryDir dir;
    check(dir.isValid(), "Goal test directory unavailable");
    HistoryStore store(dir.path());
    const auto workspace = store.createWorkspace("Goal workspace");
    const auto goal = store.createGoal({}, "  Scoped text goal  ", 2, workspace);
    check(store.conversation(goal.conversationId)->workspaceId == workspace && goal.id.size() == 36 &&
          goal.revision == 1 && goal.objective == "Scoped text goal" && goal.status == HistoryGoalStatus::Paused,
          "Creating a goal for a new conversation did not initialize durable scope");
    rejected([&] { store.createGoal(goal.conversationId, "Replace it", 2); }, "Creation silently replaced an existing goal");
    rejected([&] { store.createGoal({}, QString(8193, 'x'), 2, workspace); }, "Over-limit objective accepted");
    rejected([&] { run(store, goal); }, "Unconfirmed goal was admitted");
    const auto normal = ordinary(store, goal.conversationId, "normal");
    rejected([&] { run(store, goal, true); }, "Goal admitted while ordinary work was running");
    check(store.turns(goal.conversationId).size() == 1 && store.goal(goal.conversationId)->admittedRounds == 0,
          "Rejected admission left a run or charge");
    store.finish(normal.runId, normal.attemptId, HistoryOutcome::Completed, "Ordinary reply");
    const auto neighbor = store.createConversation("Outside goal conversation", workspace);
    const auto neighborQuestion = ordinary(store, neighbor, "newer prompt");
    check(store.finish(neighborQuestion.runId, neighborQuestion.attemptId, HistoryOutcome::Completed, "Outside reply"),
          "Could not settle neighbor question");

    auto substitutedObjective = goal;
    substitutedObjective.objective = "Unexpected text for the same revision";
    rejected([&] { run(store, substitutedObjective, true); }, "Admission accepted an altered objective");

    const auto first = run(store, goal, true);
    check(store.searchConversations({}, false, workspace).front().id == neighbor,
          "Goal round displaced the latest user question");
    check(first.round.runId == first.admission.runId && first.round.number == 1 && first.round.goalId == goal.id &&
          first.previousReports.isEmpty() && store.goal(goal.conversationId)->activeRunId == first.round.runId,
          "First work round did not acquire its own durable identity");
    check(!store.finish(first.round.runId, first.admission.attemptId, HistoryOutcome::Completed, "Ordinary finish"),
          "Ordinary settlement bypassed goal validation");
    rejected([&] { store.retry(first.admission.taskId, "retry-as-chat"); }, "Ordinary retry replayed a goal task");
    auto wrongRound = first.round;
    ++wrongRound.number;
    check(!store.finishGoalRound(wrongRound, first.admission.attemptId, HistoryOutcome::Completed, "Wrong round", GoalDisposition::Complete),
          "A different round number finalized the run");
    ModelUsage invalidUsage;
    invalidUsage.reportedCalls = 1;
    rejected([&] {
        store.finishGoalRound(first.round, first.admission.attemptId, HistoryOutcome::Completed,
                              "Rollback on invalid usage", GoalDisposition::Continue, invalidUsage);
    }, "Invalid usage accepted");
    check(store.goal(goal.conversationId)->status == HistoryGoalStatus::Running && store.turns(goal.conversationId).last().status == "running",
          "Failure to write usage partially finalized the goal");
    check(complete(store, first, "Private draft", GoalDisposition::Continue), "Goal report did not settle");
    check(!complete(store, first, "Late duplicate", GoalDisposition::Complete), "A duplicate report changed a settled run");
    const auto ready = *store.goal(goal.conversationId);
    check(ready.status == HistoryGoalStatus::Ready && ready.activeRunId.isEmpty() && ready.admittedRounds == 1,
          "Continuable goal failed to release the first run");
    rejected([&] { run(store, ready, false, alternate); }, "Automatic admission switched the approved endpoint");
    const auto second = run(store, ready);
    check(second.round.number == 2 && second.previousReports.size() == 1 && second.previousReports.front() == "Private draft",
          "A subsequent round lost its approved report");
    check(complete(store, second, "Revised draft", GoalDisposition::Continue), "Second goal settlement failed");
    const auto exhausted = *store.goal(goal.conversationId);
    check(exhausted.status == HistoryGoalStatus::Blocked && exhausted.statusDetail == "round_limit" && exhausted.admittedRounds == 2,
          "Goal continued after exhausting its round budget");
    rejected([&] { run(store, exhausted, true); }, "Resume bypassed the round limit");

    const auto nextChat = ordinary(store, goal.conversationId, "later-question");
    store.finish(nextChat.runId, nextChat.attemptId, HistoryOutcome::Completed, "Second ordinary reply");
    const auto transcript = store.turns(goal.conversationId);
    const auto context = store.turns(goal.conversationId, HistoryTurnScope::OrdinaryContext);
    check(transcript.size() == 4 && transcript[1].text == "Private draft" && context.size() == 2 && context[0].runId == normal.runId,
          "Goal report exposed to ordinary context or absent from visible transcript");
    const auto digest = contextSummaryDigest(goal.conversationId, {{normal.runId, context[0].prompt, context[0].text},
                                                                   {nextChat.runId, context[1].prompt, context[1].text}});
    store.applySummary({goal.conversationId, nextChat.runId, "Verified context summary", endpoint, model, digest});
    rejected([&] { store.applySummary({goal.conversationId, second.round.runId, "Private", endpoint, model, digest}); },
             "Goal work became selectable as ordinary summary context");
    const auto branch = store.branchFrom(second.round.runId);
    check(!store.goal(branch) && store.turns(branch).size() == 3 && store.turns(branch, HistoryTurnScope::OrdinaryContext).size() == 1,
          "Branch inherited an active goal or exposed copied goal context");
}

void revisionAndEndpointChanges()
{
    QTemporaryDir dir;
    check(dir.isValid(), "Goal test directory unavailable");
    HistoryStore store(dir.path());
    const auto goal = store.createGoal({}, "Initial objective", 4);
    const auto first = run(store, goal, true);
    check(complete(store, first, "Report under initial endpoint", GoalDisposition::Continue), "Initial report failed");
    check(store.pauseGoal(*store.goal(goal.conversationId)), "Could not disarm the run");
    const auto second = run(store, *store.goal(goal.conversationId), true, alternate);
    check(second.previousReports.isEmpty(), "Report crossed an endpoint boundary");
    const auto replacement = store.editGoal(*store.goal(goal.conversationId), "Replacement objective", 2);
    check(replacement.revision == 2 && replacement.admittedRounds == 0 && replacement.status == HistoryGoalStatus::Paused,
          "Editing did not create a new disarmed revision");
    check(!store.pauseGoal(goal) && !store.clearGoal(goal), "Old revision deleted or paused the replacement");
    check(complete(store, second, "Revoked late result", GoalDisposition::Complete) &&
          store.turns(goal.conversationId).last().status == "cancelled" && store.turns(goal.conversationId).last().text.isEmpty(),
          "Revoked result was saved to the transcript");
    const auto third = run(store, replacement, true);
    check(third.round.number == 1 && third.round.revision == 2 && third.previousReports.isEmpty(),
          "New revision inherited previous reports or budget");
    check(store.clearGoal(replacement) && !store.goal(goal.conversationId), "Failed to clear the current goal");
    check(complete(store, third, "Revoked after deletion", GoalDisposition::Complete) && !store.goal(goal.conversationId),
          "Cleared goal revived after a later result");
    check(store.turns(goal.conversationId).last().text.isEmpty(), "Clearing did not revoke the old model results");
}

void recovery()
{
    QTemporaryDir dir;
    check(dir.isValid(), "Goal test directory unavailable");
    QString session;
    QString interrupted;
    {
        HistoryStore store(dir.path());
        session = store.createConversation("Old conversation");
    }
    sqlite3* old = nullptr;
    const auto database = QDir(dir.path()).filePath("history.sqlite3").toUtf8();
    const int opened = sqlite3_open(database.constData(), &old);
    const int migrated = opened == SQLITE_OK ? sqlite3_exec(old, "BEGIN;" LOOM_TEST_REMOVE_GOALS_SQL "PRAGMA user_version=9; COMMIT;",
                                                            nullptr, nullptr, nullptr) : opened;
    sqlite3_close(old);
    check(migrated == SQLITE_OK, "Could not construct an old history fixture");
    {
        HistoryStore store(dir.path());
        check(store.conversation(session).has_value() && !store.goal(session), "Migration lost an ordinary conversation");
        const auto goal = store.createGoal(session, "Resume after interruption", 4);
        const auto first = run(store, goal, true);
        check(complete(store, first, "Prior durable report", GoalDisposition::Continue), "Could not create a revised first report");
        interrupted = run(store, *store.goal(session)).round.runId;
    }
    {
        HistoryStore store(dir.path());
        const auto paused = *store.goal(session);
        check(paused.status == HistoryGoalStatus::Paused && paused.statusDetail == "interrupted" && paused.admittedRounds == 2 &&
              paused.activeRunId.isEmpty() && store.turns(session).last().status == "interrupted", "Recovered goal restarted or forgot an admitted round");
        rejected([&] { run(store, paused); }, "Cold launch permitted an automatic round");
        const auto third = run(store, paused, true);
        check(third.round.number == 3 && third.round.runId != interrupted && third.previousReports.size() == 1 &&
              third.previousReports[0] == "Prior durable report", "Resumed work reused an interrupted attempt or lost an earlier report");
        check(complete(store, third, "Third committed report", GoalDisposition::Continue), "Could not finish resumed work");
        store.setArchived(session, true);
        store.setArchived(session, false);
        check(store.goal(session)->status == HistoryGoalStatus::Paused, "Archiving retained an automatic continuation");
        const auto fourth = run(store, *store.goal(session), true);
        check(complete(store, fourth, "Final report", GoalDisposition::Complete) &&
              store.goal(session)->status == HistoryGoalStatus::Completed, "Completion at the budget boundary was not preserved");
    }
}
}

int main()
{
    try {
        roundTransactionsAndIsolation();
        revisionAndEndpointChanges();
        recovery();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
