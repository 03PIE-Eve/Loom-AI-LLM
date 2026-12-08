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
}
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try { exercise(); } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
