#include "schema_fixture.hpp"
#include "history_store.hpp"
#include "../../src/context_scope.hpp"
#include "sqlite3.h"
#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;
namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class F> void rejected(F function) {
    try { function(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected summary rejection");
}
void exercise()
{
    QTemporaryDir root;
    HistoryAdmission first, last;
    const QString answer = QStringLiteral("回答\nquoted \"private\" and %3");
    {
        HistoryStore db(root.path());
        first = db.submit({{}, "1", "Q1", "replay"});
        db.finish(first.runId, first.attemptId, HistoryOutcome::Completed, answer);
        auto gap = db.submit({first.conversationId, "2", "failed material", "replay"});
        db.finish(gap.runId, gap.attemptId, HistoryOutcome::Failed, "not selected");
        last = db.submit({first.conversationId, "3", "Q2", "replay"});
        db.finish(last.runId, last.attemptId, HistoryOutcome::Completed, "A2");
    }
    sqlite3* old = nullptr;
    const auto file = QDir(root.path()).filePath("history.sqlite3").toUtf8();
    check(sqlite3_open_v2(file.constData(), &old, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK, "fixture open");
    const int rc = sqlite3_exec(old, LOOM_TEST_REMOVE_WORKSPACES_SQL "DROP TABLE conversation_summaries; PRAGMA user_version=5", nullptr, nullptr, nullptr);
    sqlite3_close(old);
    check(rc == SQLITE_OK, "physical v5 fixture");
    const auto id = first.conversationId;
    QVector<ContextSummaryTurn> prefix{{first.runId, "Q1", answer}};
    HistorySummary summary{id, first.runId, "short", "http://127.0.0.1/v1/chat/completions", "local", contextSummaryDigest(id,prefix)};
    {
        HistoryStore db(root.path());
        check(!db.activeSummary(id), "migrating history defaults to full messages");
        db.applySummary(summary);
        const auto other = db.createConversation("Other");
        auto forged = summary;
        forged.conversationId = other;
        rejected([&] { db.applySummary(forged); });
        forged = summary; forged.endRunId = last.runId;
        rejected([&] { db.applySummary(forged); });
        forged.digest = contextSummaryDigest(id, {{last.runId,"Q2","A2"}});
        rejected([&] { db.applySummary(forged); });
        forged = summary; forged.digest = contextSummaryDigest(id, {{first.runId,"Q1","modified"}});
        rejected([&] { db.applySummary(forged); });
        check(db.activeSummary(id)->digest == summary.digest && !db.activeSummary(other), "failed replacement rolls back");
    }
    {
        HistoryStore db(root.path());
        const auto active = db.activeSummary(id);
        check(active && active->text == "short" && active->endpoint == summary.endpoint && active->model == summary.model
              && active->endRunId == first.runId, "choice, scope and receiving route survive reopen");
        prefix.append({last.runId, "Q2", "A2"});
        summary.endRunId = last.runId;
        summary.digest = contextSummaryDigest(id, prefix);
        summary.text = "new";
        db.applySummary(summary);
        auto branch = db.branchFrom(last.runId);
        check(!db.activeSummary(branch) && db.turns(branch).size() == 3, "branch inherits original messages only");
        auto retry = db.retry(first.taskId, "again");
        check(db.turns(id).last().prompt == "Q1" && db.turns(id).last().taskId == first.taskId, "retry retains original task");
        db.finish(retry.runId, retry.attemptId, HistoryOutcome::Cancelled, {});
        db.setArchived(id, true);
        check(db.activeSummary(id)->text == "new", "archive preserves user choice");
        db.restoreFullHistory(id);
        db.restoreFullHistory(id);
        check(!db.activeSummary(id) && db.turns(id).first().text == answer && db.turns(id).at(2).text == "A2",
              "restore drops selection and leaves original reports intact");
    }
}

HistorySubmission localText(const QString& id, const QString& key, const QString& question)
{
    return {id, key, question, QStringLiteral("vllm"), QStringLiteral("text-fixture"),
            QStringLiteral("http://127.0.0.1:8000/v1/chat/completions")};
}

ContextSummaryTurn complete(HistoryStore& db, const HistorySubmission& input, const QString& answer)
{
    const auto admission = db.submit(input);
    check(db.finish(admission.runId, admission.attemptId, HistoryOutcome::Completed, answer), "fixture run did not finish");
    return {admission.runId, input.prompt, answer};
}

void verifyRejectedSubmission(HistoryStore& db, const HistorySubmission& input, const HistorySummaryUpdate& update,
                              const std::function<bool()>& cancelled = {})
{
    const auto summary = db.activeSummary(input.conversationId);
    const auto stats = db.statistics(input.conversationId);
    const auto events = db.eventsAfter(input.conversationId, 0);
    rejected([&] { db.submit(input, update, cancelled); });
    const auto after = db.statistics(input.conversationId);
    check(db.activeSummary(input.conversationId) == summary && after.tasks == stats.tasks && after.runs == stats.runs &&
          after.completedRuns == stats.completedRuns && db.eventsAfter(input.conversationId, 0).size() == events.size(),
          "a rejected summary submission must not persist a summary, task, run, or event");
}

void atomicCompaction()
{
    QTemporaryDir root;
    check(root.isValid(), "temporary history root");
    QString id;
    HistoryAdmission admitted;
    HistorySummary replacement;
    {
        HistoryStore db(root.path());
        id = db.createConversation("Atomic text fixture");
        const auto input = localText(id, "next", "What is next for the Blue Water station?");
        QVector<ContextSummaryTurn> turns{
            complete(db, localText(id, "first", "Where are the old notebooks?"), "They are stored at the Blue Water station."),
            complete(db, localText(id, "second", "What should happen to the covers?"), "Inspect them before Friday."),
            complete(db, localText(id, "third", "Who reviews the report?"), "A separate local reviewer.")
        };
        HistorySummary prior{id, turns.first().runId, "Notebooks at Blue Water.", input.endpoint, input.model,
                             contextSummaryDigest(id, turns.mid(0, 1))};
        db.applySummary(prior);
        replacement = {id, turns.at(1).runId, "Blue Water checks notebook covers by Friday.", input.endpoint,
                       input.model, contextSummaryDigest(id, turns.mid(0, 2))};

        HistorySummaryUpdate update{replacement, prior, contextSummaryDigest(id, turns)};
        turns.append(complete(db, localText(id, "other-send", "When is the next session?"), "On Friday morning."));
        verifyRejectedSubmission(db, input, update); // New turns beyond the projected range still invalidate admission.
        update.contextDigest = contextSummaryDigest(id, turns);

        auto updatedPrior = prior;
        updatedPrior.text = "The user edited the previous summary.";
        db.applySummary(updatedPrior);
        verifyRejectedSubmission(db, input, update);
        update.expected = updatedPrior;

        auto forged = update;
        forged.replacement.digest = contextSummaryDigest(id, turns.mid(1, 1));
        verifyRejectedSubmission(db, input, forged);

        bool pendingAdmissionObserved = false;
        verifyRejectedSubmission(db, input, update, [&] {
            const auto pending = db.turns(id).last();
            pendingAdmissionObserved = db.activeSummary(id) == replacement &&
                pending.prompt == input.prompt && pending.status == "running";
            return true;
        });
        check(pendingAdmissionObserved, "cancellation must roll back the prepared summary and run before commit");

        const auto eligible = plainContextTurns(db.turns(id), input);
        check(eligible && contextSummaryDigest(id, *eligible) == update.contextDigest, "plain completed text must be eligible");
        admitted = db.submit(input, update);
        const auto admittedTurns = db.turns(id);
        check(!admitted.replayed && admitted.conversationId == id && admittedTurns.size() == 5 &&
              admittedTurns.last().runId == admitted.runId && admittedTurns.last().status == "running" &&
              admittedTurns.first().text == turns.first().answer && admittedTurns.at(2).text == turns.at(2).answer &&
              db.activeSummary(id) == replacement, "the new run and projected range must commit together without losing raw text");
        check(db.finish(admitted.runId, admitted.attemptId, HistoryOutcome::Completed, "Review the report."),
              "admitted fixture run did not finish");

        const auto events = db.eventsAfter(id, 0).size();
        forged.expected.reset();
        forged.contextDigest.clear();
        const auto replay = db.submit(input, forged);
        check(replay.replayed && replay.runId == admitted.runId && replay.taskId == admitted.taskId &&
              db.activeSummary(id) == replacement && db.turns(id).size() == 5 && db.eventsAfter(id, 0).size() == events,
              "idempotent replay must not admit another run or apply a stale summary");
    }
    HistoryStore reopened(root.path());
    const auto persisted = reopened.turns(id);
    check(reopened.activeSummary(id) == replacement && persisted.size() == 5 &&
          persisted.at(1).runId == replacement.endRunId && persisted.last().runId == admitted.runId &&
          persisted.last().status == "completed", "summary range and admitted run must survive cold reopen");
}

void compactionRejectsMixedContext()
{
    QTemporaryDir root;
    check(root.isValid(), "temporary eligibility root");
    HistoryStore db(root.path());
    const auto id = db.createConversation("Eligibility fixture");
    const auto input = localText(id, "mixed-request", "Continue the conversation.");
    const auto first = complete(db, localText(id, "text", "Where is the report?"), "In the notebook.");
    const auto image = HistoryImage{QStringLiteral("fixture.png"),
        QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/pLYAAAAASUVORK5CYII="),
        QStringLiteral("image/png"), {}};
    auto withImage = input;
    withImage.image = image;
    auto withMaterial = input;
    withMaterial.materials.append({QStringLiteral("fixture.txt"), QByteArrayLiteral("private material")});
    auto withMode = input;
    withMode.mode = "agent";
    auto withModel = input;
    withModel.model = "another-local-model";
    auto withEndpoint = input;
    withEndpoint.endpoint = "http://127.0.0.1:8001/v1/chat/completions";
    auto withProvider = input;
    withProvider.provider = "replay";
    const auto prefix = contextSummaryDigest(id, {first});
    for (const auto& other : {withImage, withMaterial, withMode, withModel, withEndpoint, withProvider}) {
        check(!plainContextTurns(db.turns(id), other), "an ineligible submission produced a plain text prefix");
        const HistorySummaryUpdate update{{id, first.runId, "Report in notebook.", other.endpoint, other.model, prefix}, {}, prefix};
        verifyRejectedSubmission(db, other, update);

        const auto mixedId = db.createConversation("Mixed history fixture");
        const auto mixedBase = complete(db, localText(mixedId, "base", "Where is the report?"), "In the notebook.");
        auto mixedInput = other;
        mixedInput.conversationId = mixedId;
        const auto mixed = complete(db, mixedInput, "This context is not plain text on the requested route.");
        const auto next = localText(mixedId, "after-mixed", "Continue with the report.");
        check(!plainContextTurns(db.turns(mixedId), next), "an ineligible history turn produced a plain text prefix");
        const HistorySummaryUpdate mixedUpdate{
            {mixedId, mixedBase.runId, "Report in notebook.", next.endpoint, next.model, contextSummaryDigest(mixedId, {mixedBase})},
            {}, contextSummaryDigest(mixedId, {mixedBase, mixed})};
        verifyRejectedSubmission(db, next, mixedUpdate);
    }

    const auto remoteId = db.createConversation("Remote route fixture");
    auto remote = localText(remoteId, "remote-history", "This route isn't local.");
    remote.endpoint = "https://example.invalid/v1/chat/completions";
    const auto remoteTurn = complete(db, remote, "No network is involved in this fixture.");
    remote.requestKey = "remote-next";
    const auto remoteDigest = contextSummaryDigest(remoteId, {remoteTurn});
    check(!plainContextTurns(db.turns(remoteId), remote), "matching nonlocal routes cannot authorize automatic compaction");
    verifyRejectedSubmission(db, remote, {{remoteId, remoteTurn.runId, "Short.", remote.endpoint, remote.model, remoteDigest},
                                          {}, remoteDigest});
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        exercise();
        atomicCompaction();
        compactionRejectsMixedContext();
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
