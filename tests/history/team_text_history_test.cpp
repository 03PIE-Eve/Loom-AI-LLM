#include "history_store.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <sqlite3.h>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <stdexcept>

using namespace loom_ai;
using namespace loom_ai::ports;
using Role = TeamTextRole;
using Status = TeamTextRoleStatus;
using Error = TeamTextRoleError;

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

namespace {

const QString source = QStringLiteral("  原始获准文字\n只能发送本轮  ");
const QString provider = QStringLiteral("vllm");
const QString model = QStringLiteral("local-fixture");
const QString endpoint = QStringLiteral("http://127.0.0.1:8000/v1/chat/completions");
const QString reviewText = QStringLiteral("已核验的审阅");
const QString summaryText = QStringLiteral("已核验的摘要");
const ModelUsage usage{{15, 3, 18}, 1, 1};

QString token()
{
    return skillPresetId("loom.summary", "1.0.0", QString(64, 'a'), "Approved summary instructions");
}

struct Approved {
    HistoryAdmission admission;
    TeamTextIdentity identity;
};

Approved submit(HistoryStore& store, const QString& conversation, const QString& request, const QString& workspace = {})
{
    Approved approved;
    approved.admission = store.submitTeamText(conversation, request, source, token(), provider, model, endpoint,
                                              &approved.identity, workspace);
    CHECK(validTeamTextIdentity(approved.identity));
    CHECK(approved.identity.owner.runId == approved.admission.runId && approved.identity.owner.taskId == approved.admission.taskId);
    return approved;
}

TeamTextChild child(const TeamTextIdentity& parent, Role role)
{
    return {parent, role, teamTextChildId(parent, role)};
}

QString report(const QString& review, const QString& summary)
{
    return QStringLiteral("## 审阅\n\n%1\n\n## 摘要\n\n%2").arg(review, summary);
}

template<class F> void denied(F&& call)
{
    try { call(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected team admission rejection");
}

template<class Exercise> void readDatabase(const QString& directory, Exercise exercise)
{
    const auto fileName = QDir(directory).filePath(QStringLiteral("history.sqlite3")).toUtf8();
    sqlite3* raw = nullptr;
    const auto opened = sqlite3_open_v2(fileName.constData(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    CHECK(opened == SQLITE_OK);
    exercise(raw);
}

void checkApprovalAndSettlement(const QString& directory)
{
    QString originalTask;
    QString originalConversation;
    {
        HistoryStore store(directory);
        const auto workspace = store.createWorkspace("Approved workspace");
        const auto approved = submit(store, {}, "team-request", workspace);
        const auto& identity = approved.identity;
        originalTask = approved.admission.taskId;
        const auto& conversation = approved.admission.conversationId;
        originalConversation = conversation;
        CHECK(identity.owner.workspaceId == workspace && identity.inputSha256 == teamTextInputDigest(source));
        CHECK(store.teamTextCurrent(identity));
        const auto replay = submit(store, {}, "team-request", workspace);
        CHECK(replay.admission.replayed && sameTeamTextIdentity(replay.identity, identity));
        denied([&] { submit(store, conversation, "new-awarded-key", {}); });
        denied([&] {
            TeamTextIdentity unexpected;
            store.submitTeamText(conversation, "team-request", source + " changed", token(), provider, model, endpoint, &unexpected, workspace);
        });
        denied([&] { store.submit({conversation, "generic-team", source, provider, model, endpoint, {}, "agent", teamTextPreset}); });
        denied([&] { store.retry(approved.admission.taskId, "forged-retry"); });
        CHECK(!store.finish(approved.admission.runId, approved.admission.attemptId, HistoryOutcome::Completed, "generic report"));

        const auto reviewer = child(identity, Role::Reviewer);
        const auto summarizer = child(identity, Role::Summarizer);
        auto spoofed = reviewer;
        spoofed.childId = summarizer.childId;
        auto foreign = identity;
        foreign.owner.workspaceId = "wrong-workspace";
        foreign.modelBindingSha256 = teamTextModelBindingDigest(foreign, provider, model, endpoint);
        CHECK(!store.claimTeamTextRole(spoofed) && !store.claimTeamTextRole(child(foreign, Role::Reviewer)));
        CHECK(store.claimTeamTextRole(reviewer) && store.claimTeamTextRole(summarizer));
        CHECK(!store.claimTeamTextRole(reviewer) && !store.claimTeamTextRole(summarizer));

        const TeamTextRoleResult summary{summarizer, Status::Completed, Error::None, summaryText};
        const TeamTextRoleResult review{reviewer, Status::Failed, Error::Refused, {}};
        auto twoCalls = usage;
        twoCalls.completedCalls = 2;
        CHECK(!store.settleTeamTextRole(summary, twoCalls));
        CHECK(store.settleTeamTextRole(summary, usage) && !store.settleTeamTextRole(summary, usage));
        CHECK(store.settleTeamTextRole(review, {}));
        const TeamTextResult result{identity, {review, summary}};
        auto swapped = result;
        std::swap(swapped.roles[0], swapped.roles[1]);
        auto replaced = result;
        replaced.roles[1].text = "Unverified result";
        CHECK(!store.finishTeamText(identity, swapped) && !store.finishTeamText(identity, replaced));
        CHECK(store.finishTeamText(identity, result) && !store.finishTeamText(identity, result));
        CHECK(!store.teamTextCurrent(identity) && store.interruptTeamText(identity));
        const auto turns = store.turns(conversation);
        CHECK(turns.size() == 1 && turns.first().runId == approved.admission.runId && turns.first().status == "completed");
        CHECK(turns.first().text == report(QStringLiteral("模型拒绝了本次请求。"), summaryText));
        CHECK(store.turns(conversation, HistoryTurnScope::OrdinaryContext).isEmpty());
        const auto totals = store.statistics(conversation).usage;
        CHECK(totals.completedCalls == 1 && totals.reportedCalls == 1 && totals.totalTokens == 18);

        const auto branch = store.branchFrom(approved.admission.runId);
        const auto copied = store.turns(branch);
        CHECK(copied.size() == 1 && copied.first().text == turns.first().text && store.statistics(branch).usage.completedCalls == 0);
        CHECK(store.conversation(branch)->preferredPreset.isEmpty());
        denied([&] { store.retry(copied.first().taskId, "branch-retry"); });
    }
    // A downgraded reader cannot create another attempt on the original Team task.
    readDatabase(directory, [&](sqlite3* db) {
        sqlite3_stmt* raw = nullptr;
        CHECK(sqlite3_prepare_v2(db, "INSERT INTO runs(id,task,conversation,attempt,status) VALUES('legacy-run',?,?,'legacy-attempt','running')",
                                 -1, &raw, nullptr) == SQLITE_OK);
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(raw, sqlite3_finalize);
        const auto task = originalTask.toUtf8();
        const auto conversation = originalConversation.toUtf8();
        CHECK(sqlite3_bind_text(raw, 1, task.constData(), task.size(), SQLITE_TRANSIENT) == SQLITE_OK);
        CHECK(sqlite3_bind_text(raw, 2, conversation.constData(), conversation.size(), SQLITE_TRANSIENT) == SQLITE_OK);
        CHECK(sqlite3_step(raw) == SQLITE_CONSTRAINT);
    });
}

void checkCancellation(const QString& directory)
{
    HistoryStore store(directory);
    const auto first = submit(store, {}, "stop-after-one-role");
    const auto& identity = first.identity;
    const auto reviewer = child(identity, Role::Reviewer);
    const auto summarizer = child(identity, Role::Summarizer);
    const TeamTextRoleResult review{reviewer, Status::Completed, Error::None, reviewText};
    const TeamTextRoleResult summary{summarizer, Status::Cancelled, Error::None, {}};
    CHECK(store.claimTeamTextRole(reviewer) && store.settleTeamTextRole(review, usage));
    CHECK(store.requestCancel(first.admission.runId) && !store.claimTeamTextRole(summarizer));
    CHECK(store.finishTeamText(identity, {identity, {review, summary}}));
    const auto kept = store.turns(first.admission.conversationId);
    CHECK(kept.size() == 1 && kept.first().status == "completed" &&
          kept.first().text == report(reviewText, QStringLiteral("已取消。")));

    const auto second = submit(store, {}, "cancel-both");
    const auto& cancelled = second.identity;
    const auto a = child(cancelled, Role::Reviewer);
    const auto b = child(cancelled, Role::Summarizer);
    CHECK(store.claimTeamTextRole(a) && store.claimTeamTextRole(b));
    CHECK(store.requestCancel(second.admission.runId));
    CHECK(!store.settleTeamTextRole({a, Status::Completed, Error::None, reviewText}, usage));
    const TeamTextRoleResult stoppedA{a, Status::Cancelled, Error::None, {}};
    const TeamTextRoleResult stoppedB{b, Status::Cancelled, Error::None, {}};
    CHECK(store.settleTeamTextRole(stoppedA, {}) && store.settleTeamTextRole(stoppedB, {}));
    CHECK(store.finishTeamText(cancelled, {cancelled, {stoppedA, stoppedB}}));
    const auto stopped = store.turns(second.admission.conversationId);
    CHECK(stopped.size() == 1 && stopped.first().status == "cancelled" &&
          stopped.first().text == report(QStringLiteral("已取消。"), QStringLiteral("已取消。")));
    CHECK(store.statistics(second.admission.conversationId).usage.completedCalls == 0);
}

void checkColdAndRevoked(const QString& directory)
{
    Approved first;
    Approved vacant;
    {
        HistoryStore store(directory);
        first = submit(store, {}, "exit-after-role");
        vacant = submit(store, {}, "exit-before-roles");
        const auto review = child(first.identity, Role::Reviewer);
        const auto summary = child(first.identity, Role::Summarizer);
        CHECK(store.claimTeamTextRole(review) && store.claimTeamTextRole(summary));
        CHECK(store.settleTeamTextRole({summary, Status::Completed, Error::None, summaryText}, usage));
    }
    QTemporaryDir copied;
    CHECK(copied.isValid() && QFile::copy(QDir(directory).filePath("history.sqlite3"), copied.filePath("history.sqlite3")));
    {
        HistoryStore clone(copied.path());
        CHECK(!clone.teamTextCurrent(first.identity) && !clone.claimTeamTextRole(child(first.identity, Role::Reviewer)) &&
              !clone.interruptTeamText(first.identity));
        denied([&] { submit(clone, {}, "exit-after-role"); });
    }
    // An older reader has already recorded its generic startup interruption.
    readDatabase(directory, [](sqlite3* db) {
        CHECK(sqlite3_exec(db, "INSERT INTO events(run,kind,text) SELECT id,'interrupted','' FROM runs WHERE status='running';"
                              "UPDATE runs SET status='interrupted' WHERE status='running';", nullptr, nullptr, nullptr) == SQLITE_OK);
    });
    {
        HistoryStore reopened(directory);
        const auto original = reopened.turns(first.admission.conversationId);
        const auto unused = reopened.turns(vacant.admission.conversationId);
        CHECK(original.size() == 1 && original.first().runId == first.admission.runId && original.first().status == "completed");
        CHECK(original.first().text == report(QStringLiteral("已中断。"), summaryText));
        CHECK(unused.size() == 1 && unused.first().status == "interrupted");
        CHECK(reopened.statistics(first.admission.conversationId).usage.completedCalls == 1);
        CHECK(!reopened.teamTextCurrent(first.identity) && reopened.interruptTeamText(first.identity));
        const auto oldEvents = reopened.eventsAfter(vacant.admission.conversationId, 0);
        CHECK(std::count_if(oldEvents.cbegin(), oldEvents.cend(), [](const auto& event) { return event.kind == "interrupted"; }) == 1);
        CHECK(!reopened.claimTeamTextRole(child(first.identity, Role::Reviewer)));

        const auto initialWorkspace = reopened.createWorkspace("Initial");
        const auto otherWorkspace = reopened.createWorkspace("Other");
        const auto moved = submit(reopened, {}, "move-after-role", initialWorkspace);
        const auto review = child(moved.identity, Role::Reviewer);
        const auto summary = child(moved.identity, Role::Summarizer);
        CHECK(reopened.claimTeamTextRole(review) && reopened.claimTeamTextRole(summary));
        CHECK(reopened.settleTeamTextRole({review, Status::Completed, Error::None, reviewText}, usage));
        reopened.moveConversation(moved.admission.conversationId, otherWorkspace);
        reopened.moveConversation(moved.admission.conversationId, initialWorkspace);
        CHECK(!reopened.teamTextCurrent(moved.identity) &&
              !reopened.settleTeamTextRole({summary, Status::Completed, Error::None, summaryText}, usage));
        CHECK(reopened.interruptTeamText(moved.identity) && reopened.interruptTeamText(moved.identity));
        const auto retained = reopened.turns(moved.admission.conversationId);
        CHECK(retained.size() == 1 && retained.first().text == report(reviewText, QStringLiteral("已中断。")));
        CHECK(reopened.statistics(moved.admission.conversationId).usage.completedCalls == 1);
    }
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir approval, cancellation, cold;
        CHECK(approval.isValid() && cancellation.isValid() && cold.isValid());
        checkApprovalAndSettlement(approval.path());
        checkCancellation(cancellation.path());
        checkColdAndRevoked(cold.path());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
