#include "schema_fixture.hpp"
#include "history_store.hpp"
#include "sqlite3.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;
namespace {
void check(bool ok, const char* error) { if (!ok) throw std::runtime_error(error); }
template<class F> void rejected(F f) {
    try { f(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Unexpectedly accepted plan progress update");
}
bool checked(HistoryStore& db, const HistoryAdmission& owner, const QString& step)
{
    for (const auto& event : db.eventsAfter(owner.conversationId, 0))
        if (event.kind == "plan_step" && event.runId == owner.runId && event.updateId == step) return event.planStepChecked;
    throw std::runtime_error("Source step missing");
}
void exercise()
{
    QTemporaryDir root;
    const auto s1 = QStringLiteral("plan.step.1"), s2 = QStringLiteral("plan.step.2");
    const auto report = QStringLiteral("- [ ] 草拟提纲\n- [ ] 审阅原稿");
    HistoryAdmission owner, failed;
    {
        HistoryStore db(root.path());
        owner = db.submit({{}, "a", "request", "replay", {}, {}, {}, "agent", "plan"});
        const auto& r = owner.runId;
        check(db.appendPublicEvent(r, s1, "plan_step", "草拟提纲") && db.appendPublicEvent(r, s2, "plan_step", "审阅原稿"), "add plan");
        db.appendPublicEvent(r, "other", "tool_result", "public message");
        rejected([&]{ db.appendPublicEvent(r, "fake", "plan_progress", "{}"); });
        rejected([&]{ db.setPlanStepChecked(owner.conversationId, r, s1, true); });
        db.finish(r, owner.attemptId, HistoryOutcome::Completed, report);
        failed = db.submit({{}, "b", "failed", "replay"});
        db.appendPublicEvent(failed.runId, s1, "plan_step", "Partial step");
        db.finish(failed.runId, failed.attemptId, HistoryOutcome::Failed, "Unavailable");
    }
    sqlite3* old = nullptr;
    const auto path = QDir(root.path()).filePath("history.sqlite3").toUtf8();
    check(sqlite3_open_v2(path.constData(), &old, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK, "open fixture");
    const int rc = sqlite3_exec(old, LOOM_TEST_REMOVE_WORKSPACES_SQL "DROP TABLE conversation_summaries; DROP TABLE checked_plan_steps; PRAGMA user_version=4",
                                nullptr, nullptr, nullptr);
    sqlite3_close(old);
    check(rc == SQLITE_OK, "create physical v4 fixture with completed plan");
    {
        HistoryStore db(root.path());
        const auto& id = owner.conversationId; const auto& r = owner.runId;
        check(!checked(db, owner, s1), "upgraded step starts unchecked");
        rejected([&]{ db.setPlanStepChecked(failed.conversationId, r, s1, true); });
        rejected([&]{ db.setPlanStepChecked(failed.conversationId, failed.runId, s1, true); });
        rejected([&]{ db.setPlanStepChecked(id, r, "missing", true); });
        rejected([&]{ db.setPlanStepChecked(id, r, "other", true); });
        const auto cursor = db.eventsAfter(id, 0).last().seq;
        db.setPlanStepChecked(id, r, s1, true);
        db.setPlanStepChecked(id, r, s1, true);
        db.setPlanStepChecked(id, r, s2, false);
        const auto changed = db.eventsAfter(id, cursor);
        check(changed.size() == 1 && changed.first().kind == "plan_progress", "only genuine change appends one public cursor event");
        const auto note = QJsonDocument::fromJson(changed.first().text.toUtf8()).object();
        check(note.value("stepId") == s1 && note.value("checked").toBool(), "annotation identifies selected step");
        check(db.turns(id).first().text == report && checked(db, owner, s1) && !checked(db, owner, s2), "original report intact");
        db.setArchived(id, true);
    }
    {
        HistoryStore db(root.path());
        check(checked(db, owner, s1), "reopen archived plan retains state");
        db.setPlanStepChecked(owner.conversationId, owner.runId, s2, true);
        const auto branch = db.branchFrom(owner.runId, "fork");
        HistoryAdmission copy; copy.conversationId = branch; copy.runId = db.turns(branch).first().runId;
        check(copy.runId != owner.runId && checked(db, copy, s1) && checked(db, copy, s2), "branch snapshots both ticks");
        rejected([&]{ db.setPlanStepChecked(branch, owner.runId, s1, false); });
        db.setPlanStepChecked(branch, copy.runId, s1, false);
        check(!checked(db, copy, s1) && checked(db, owner, s1), "branched plan changes independently");
        db.setArchived(owner.conversationId, false);
        db.setPlanStepChecked(owner.conversationId, owner.runId, s2, false);
        check(!checked(db, owner, s2) && checked(db, copy, s2), "updated original does not mutate branch");
    }
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { exercise(); } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
