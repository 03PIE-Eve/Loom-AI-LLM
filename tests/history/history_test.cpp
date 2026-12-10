#include "history_store.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QProcess>
#include <QTemporaryDir>
#include <sqlite3.h>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>

using namespace loom_ai;

namespace {
void verify(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Operation> void expectFailure(Operation operation)
{
    try { operation(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected storage or admission failure");
}

HistorySubmission question(const QString& conversation)
{
    return {conversation, "request", QStringLiteral("阅读资料"), "replay", "fixed", "replay://local",
            {{QStringLiteral("资料.md"), QByteArray("first\0second", 12), true, "replay://local"}}};
}

void checkHistory(const QString& directory)
{
    QString conversation;
    QString runId;
    qint64 cursor = 0;
    {
        HistoryStore store(directory);
        expectFailure([&] { HistoryStore second(directory); });
        conversation = store.createConversation(QStringLiteral("设计讨论"));
        const QString other = store.createConversation("second");
        auto input = question(conversation);
        const auto first = store.submit(input);
        runId = first.runId;
        input.materials.front().materialId = QStringLiteral("");
        const auto duplicate = store.submit(input);
        verify(duplicate.replayed && duplicate.runId == runId && duplicate.taskId == first.taskId
               && duplicate.attemptId == first.attemptId, "Input replay changed identity");
        input.materials.front().content.append('!');
        expectFailure([&] { store.submit(input); });
        input.requestKey = "another";
        expectFailure([&] { store.submit(input); });
        verify(store.turns(conversation).size() == 1, "Conflicting submission changed history");
        const auto separate = store.submit(question(other));
        verify(store.finish(separate.runId, separate.attemptId, HistoryOutcome::Failed, "offline"),
               "Second conversation could not complete independently");
        verify(store.appendPublicEvent(runId, "upd-1", "progress", "ready"), "New event discarded");
        expectFailure([&] { store.appendPublicEvent(runId, "forged-ref", "reference", "m1"); });
        verify(!store.appendPublicEvent(runId, "upd-1", "progress", "ready"), "Repeated event inserted");
        expectFailure([&] { store.appendPublicEvent(runId, "upd-1", "progress", "changed"); });
        const auto early = store.eventsAfter(conversation, 0);
        verify(early.size() == 2 && early.back().kind == "progress", "Invalid initial event page");
        cursor = early.back().seq;
        verify(!store.finish(runId, "wrong attempt", HistoryOutcome::Completed, "late"), "Stale attempt accepted");
        const auto acceptedId = store.turns(conversation).front().materials.front().materialId;
        expectFailure([&] { store.finish(runId, first.attemptId, HistoryOutcome::Completed, "invalid",
                                        {acceptedId, "out-of-scope"}); });
        verify(store.eventsAfter(conversation, cursor).isEmpty() && store.turns(conversation).front().status == "running",
               "Partial reference or terminal state escaped failed report transaction");
        verify(store.finish(runId, first.attemptId, HistoryOutcome::Completed, QStringLiteral("公开结果"),
                            {acceptedId, acceptedId}),
               "Could not commit final response");
        verify(!store.requestCancel(runId), "Cancelled completed run");
        verify(!store.appendPublicEvent(runId, "late", "progress", "late"), "Accepted late public event");
        auto denied = question(conversation);
        denied.requestKey = "denied";
        denied.materials.front().approvedEndpoint = "https://elsewhere.invalid";
        expectFailure([&] { store.submit(denied); });
        verify(store.turns(conversation).size() == 1, "Invalid material left a task or run behind");
    }
    {
        HistoryStore store(directory);
        const auto history = store.turns(conversation);
        verify(history.size() == 1 && history.front().runId == runId
               && history.front().text == QStringLiteral("公开结果"), "Missing committed result");
        const auto material = history.front().materials.value(0);
        const auto original = question(conversation).materials.front().content;
        verify(!material.materialId.isEmpty() && material.content == original && material.allowModelSend
               && material.approvedEndpoint == "replay://local"
               && material.sha256 == QCryptographicHash::hash(original, QCryptographicHash::Sha256).toHex(),
               "Material bytes, identity, hash or authorization changed");
        const auto remaining = store.eventsAfter(conversation, cursor);
        verify(remaining.size() == 2 && remaining.front().kind == "reference" && remaining.front().text == material.materialId
               && remaining.back().kind == "completed" && remaining.back().text == history.front().text,
               "Cursor lost or duplicated committed event");
        verify(store.eventsAfter(conversation, remaining.back().seq).isEmpty(), "Unexpected replay tail");
        const auto retried = store.retry(history.front().taskId, "retry");
        verify(retried.runId != runId && retried.attemptId != history.front().attemptId
               && retried.taskId == history.front().taskId && store.retry(retried.taskId, "retry").replayed,
               "Retry identity invalid");
        verify(store.requestCancel(retried.runId), "Cancel not recorded");
        verify(!store.finish(retried.runId, retried.attemptId, HistoryOutcome::Completed, "late success"),
               "Completion overrode accepted cancellation");
        verify(store.finish(retried.runId, retried.attemptId, HistoryOutcome::Cancelled, "stopped"),
               "Cancellation did not settle");
        verify(!store.finish(retried.runId, retried.attemptId, HistoryOutcome::Failed, "late failure"),
               "Late terminal update accepted");
        const auto after = store.turns(conversation);
        verify(after.size() == 2 && after.back().status == "cancelled", "Retry missing from history");
        auto newQuestion = question({});
        newQuestion.requestKey = "new-session";
        const auto created = store.submit(newQuestion);
        const auto replay = store.submit(newQuestion);
        verify(!created.conversationId.isEmpty() && replay.conversationId == created.conversationId
               && replay.replayed && created.runId == replay.runId, "New conversation was duplicated on redelivery");
        newQuestion.requestKey = "invalid-new-session";
        newQuestion.materials.front().approvedEndpoint.clear();
        expectFailure([&] { store.submit(newQuestion); });
        verify(store.conversations().size() == 3, "Rejected first prompt left an empty conversation");
    }
}

void checkCrashRecovery(const QString& directory)
{
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), {"--crash", directory});
    verify(child.waitForFinished(15000) && child.exitStatus() == QProcess::NormalExit
           && child.exitCode() == 0, "Crash fixture failed");
    QString id;
    {
        HistoryStore store(directory);
        const auto conversations = store.conversations();
        verify(conversations.size() == 1, "Crashed conversation not durable");
        id = conversations.front().id;
        const auto turns = store.turns(id);
        const auto events = store.eventsAfter(id, 0);
        verify(turns.size() == 1 && turns.front().status == "interrupted", "Orphan run not interrupted");
        verify(events.size() == 2 && events.back().kind == "interrupted", "Recovery event missing");
    }
    HistoryStore store(directory);
    verify(store.eventsAfter(id, 0).size() == 2, "Recovery event duplicated");
    const auto retried = store.retry(store.turns(id).front().taskId, "after-crash");
    verify(store.finish(retried.runId, retried.attemptId, HistoryOutcome::Completed, "recovered"),
           "Explicit retry after crash failed");
}

void checkUsage(const QString& directory)
{
    QString conversation, branch;
    ModelUsage usage;
    usage.completedCalls = 2;
    usage.reportedCalls = 1;
    usage.inputTokens = 13;
    usage.outputTokens = 4;
    usage.totalTokens = 17;
    {
        HistoryStore store(directory);
        conversation = store.createConversation("usage");
        const auto admitted = store.submit(question(conversation));
        auto bad = usage;
        bad.totalTokens = 100;
        expectFailure([&] { store.finish(admitted.runId, admitted.attemptId, HistoryOutcome::Completed, "bad", {}, bad); });
        verify(!store.statistics(conversation).usage.completedCalls, "Rolled-back usage was counted");
        verify(store.finish(admitted.runId, admitted.attemptId, HistoryOutcome::Completed, "answer", {}, usage),
               "Missing successful usage");
        verify(!store.finish(admitted.runId, admitted.attemptId, HistoryOutcome::Completed, "duplicate", {}, usage),
               "Repeated completion counted usage twice");
        branch = store.branchFrom(admitted.runId);
        const auto retry = store.retry(admitted.taskId, "retry");
        ModelUsage missing;
        missing.completedCalls = 1;
        verify(store.finish(retry.runId, retry.attemptId, HistoryOutcome::Failed, "tool failed", {}, missing),
               "Prior completed model call was dropped after a tool failed");
    }
    HistoryStore reopened(directory);
    const auto stats = reopened.statistics(conversation);
    verify(stats.tasks == 1 && stats.runs == 2 && stats.completedRuns == 1 && stats.usage.reportedCalls == 1
           && stats.usage.completedCalls == 3 && stats.usage.totalTokens == 17, "Session statistics failed to reopen");
    const auto inherited = reopened.statistics(branch);
    verify(inherited.tasks == 1 && inherited.usage.completedCalls == 0, "Branch counted copied calls again");
    bool seen = false;
    for (const auto& event : reopened.eventsAfter(branch, 0)) if (event.kind == "model_usage") seen = true;
    verify(seen, "Copied turn lost public usage evidence");
}

void checkImages(const QString& directory)
{
    const QString endpoint("http://127.0.0.1:8000/v1/chat/completions");
    const QString model("vision-fixture");
    const auto png = QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/pLYAAAAASUVORK5CYII=");
    const auto sha = QCryptographicHash::hash(png, QCryptographicHash::Sha256).toHex();
    HistoryAdmission admitted;
    {
        HistoryStore store(directory);
        HistorySubmission input{{}, "image", "what is in this picture?", "vllm", model, endpoint};
        input.image = HistoryImage{QStringLiteral("样图.png"), png, "image/png", {}};
        admitted = store.submit(input);
        verify(store.submit(input).runId == admitted.runId && store.submit(input).replayed,
               "Image delivery did not reuse the original admission");

        auto bad = input;
        bad.image->content[16] = 0x10;
        expectFailure([&] { store.submit(bad); });
        bad = input;
        bad.image->name = "alternate.png";
        expectFailure([&] { store.submit(bad); });

        bad = input;
        bad.requestKey = "invalid-image";
        bad.image->sha256 = QByteArray(64, '0');
        expectFailure([&] { store.submit(bad); });
        bad.image->sha256.clear();
        bad.image->mimeType = "image/jpeg";
        expectFailure([&] { store.submit(bad); });
        bad.image = input.image;
        bad.image->name = "C:/private/fixture.png";
        expectFailure([&] { store.submit(bad); });
        bad.image = input.image;
        bad.image->content.resize(4 * 1024 * 1024 + 1);
        expectFailure([&] { store.submit(bad); });
        bad.image = input.image;
        bad.mode = "agent";
        expectFailure([&] { store.submit(bad); });
        bad.mode = "direct";
        bad.endpoint = "https://elsewhere.invalid/v1/chat/completions";
        expectFailure([&] { store.submit(bad); });
        bad.endpoint = endpoint;
        bad.materials.append({"manual.txt", "text", true, endpoint});
        expectFailure([&] { store.submit(bad); });
        verify(store.conversations().size() == 1 && store.turns(admitted.conversationId).size() == 1,
               "Rejected image input left a conversation or task behind");
        verify(store.finish(admitted.runId, admitted.attemptId, HistoryOutcome::Completed, "one blue square"),
               "Image task did not settle");
    }
    {
        HistoryStore store(directory);
        const auto& conversation = admitted.conversationId;
        const auto turn = store.turns(conversation).front();
        verify(turn.image && turn.image->name == QStringLiteral("样图.png") && turn.image->content.isEmpty() &&
               turn.image->mimeType == "image/png" && turn.image->sha256 == sha && turn.materials.isEmpty(),
               "Restored transcript lost image metadata or loaded image bytes into legacy materials");
        verify(!store.turns(conversation, HistoryTurnScope::OrdinaryContext).front().image,
               "Image metadata escaped into ordinary context");
        verify(store.searchMessages("blue square").size() == 1 && store.searchMessages(QStringLiteral("样图.png")).isEmpty(),
               "Image attachment changed message-only search behavior");
        const auto restored = store.imageForRetry(conversation, turn.taskId, model, endpoint);
        verify(restored && restored->content == png && restored->sha256 == sha, "Original image snapshot failed to restore");
        verify(!store.imageForRetry(conversation, turn.taskId, "changed-model", endpoint) &&
               !store.imageForRetry(conversation, turn.taskId, model, "http://127.0.0.1:8001/v1/chat/completions") &&
               !store.imageForRetry("other", turn.taskId, model, endpoint), "Image was released for the wrong owner or route");
        const auto preview = store.imageForPreview(conversation, admitted.runId, false, QString{});
        verify(preview && preview->name == turn.image->name && preview->content == png && preview->sha256 == sha,
               "Local preview did not restore the saved image by Run");
        const auto otherConversation = store.createConversation("Unrelated conversation");
        verify(!store.imageForPreview(otherConversation, admitted.runId, false, {}) &&
               !store.imageForPreview(conversation, turn.taskId, false, {}),
               "Local preview released an image without the matching conversation and Run");
        const auto workspace = store.createWorkspace("Photo conversation workspace");
        const auto otherWorkspace = store.createWorkspace("Unrelated workspace");
        store.moveConversation(conversation, workspace);
        verify(!store.imageForPreview(conversation, admitted.runId, false, QString{}) &&
               !store.imageForPreview(conversation, admitted.runId, false, otherWorkspace) &&
               store.imageForPreview(conversation, admitted.runId, false, workspace) &&
               store.imageForPreview(conversation, admitted.runId, false, {}),
               "Local preview did not verify the workspace as currently persisted");
        store.setArchived(conversation, true);
        verify(!store.imageForPreview(conversation, admitted.runId, false, workspace) &&
               store.imageForPreview(conversation, admitted.runId, true, workspace),
               "Local preview ignored the archive scope");
        store.setArchived(conversation, false);
        expectFailure([&] { store.retry(turn.taskId, "retry"); });
        expectFailure([&] { store.retry(turn.taskId, "retry", QByteArray(64, '0')); });
        const auto retry = store.retry(turn.taskId, "retry", sha);
        verify(retry.runId != admitted.runId && retry.taskId == admitted.taskId && store.retry(turn.taskId, "retry", sha).replayed,
               "Approved image retry did not create a distinct, idempotent attempt");
        verify(store.finish(retry.runId, retry.attemptId, HistoryOutcome::Cancelled, "stopped"), "Image retry did not settle");
        const auto retryPreview = store.imageForPreview(conversation, retry.runId, false, workspace);
        verify(retryPreview && retryPreview->content == png, "Retry lost the locally stored image preview");

        const auto branch = store.branchFrom(admitted.runId);
        const auto copied = store.turns(branch).front();
        verify(copied.taskId != turn.taskId && copied.materials.isEmpty() && copied.image && copied.image->sha256 == sha &&
               copied.image->content.isEmpty() && !store.turns(branch, HistoryTurnScope::OrdinaryContext).front().image,
               "Branch did not preserve photo metadata without forwarding it");
        const auto branchImage = store.imageForRetry(branch, copied.taskId, model, endpoint);
        verify(branchImage && branchImage->content == png && !store.imageForRetry(branch, turn.taskId, model, endpoint),
               "Branch retry did not validate the copied task's own scope");
        const auto branchPreview = store.imageForPreview(branch, copied.runId, false, workspace);
        verify(branchPreview && branchPreview->content == png && branchPreview->sha256 == sha &&
               !store.imageForPreview(branch, admitted.runId, false, workspace) &&
               !store.imageForPreview(conversation, copied.runId, false, workspace),
               "Branch preview did not use the copied Run's own scope");
    }
    {
        sqlite3* raw = nullptr;
        const auto opened = sqlite3_open_v2((directory + "/history.sqlite3").toUtf8().constData(), &raw, SQLITE_OPEN_READWRITE, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> legacy(raw, sqlite3_close_v2);
        verify(opened == SQLITE_OK, "Legacy SQL fixture could not read the image database");
        sqlite3_stmt* statement = nullptr;
        const auto prepared = sqlite3_prepare_v2(raw, "SELECT user_version,(SELECT count(*) FROM materials) FROM pragma_user_version",
                                                 -1, &statement, nullptr);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> proof(statement, sqlite3_finalize);
        verify(prepared == SQLITE_OK && sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int(statement, 0) == 10 &&
               sqlite3_column_int(statement, 1) == 0, "Image data reached legacy material rows or changed the history schema version");
        proof.reset();
        verify(sqlite3_exec(raw, "UPDATE task_image_snapshots_v1 SET content=CAST(substr(content,1,16)||X'10'||substr(content,18) AS BLOB)",
                            nullptr, nullptr, nullptr) == SQLITE_OK, "Could not simulate image data corruption");
    }
    HistoryStore reopened(directory);
    verify(!reopened.imageForRetry(admitted.conversationId, admitted.taskId, model, endpoint),
           "Corrupted image was available for retry");
    verify(!reopened.imageForPreview(admitted.conversationId, admitted.runId, false, {}),
           "Corrupted image was available for preview");
    expectFailure([&] { reopened.retry(admitted.taskId, "after-corruption", sha); });
    verify(reopened.turns(admitted.conversationId).size() == 2, "Corrupted image retry added a Run");
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        const auto args = app.arguments();
        if (args.size() == 3 && args[1] == "--crash") {
            HistoryStore store(args[2]);
            store.submit(question(store.createConversation("interrupted")));
            std::_Exit(0); // Simulate process death without connection cleanup.
        }
        QTemporaryDir history;
        QTemporaryDir crash;
        QTemporaryDir images;
        verify(history.isValid() && crash.isValid() && images.isValid(), "Could not create test directories");
        checkHistory(history.path());
        checkUsage(history.path());
        checkCrashRecovery(crash.path());
        checkImages(images.path());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
