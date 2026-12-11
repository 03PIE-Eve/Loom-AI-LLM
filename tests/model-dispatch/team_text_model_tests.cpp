#include "model_dispatch.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;

constexpr unsigned reviewBit = 1;
constexpr unsigned summaryBit = 2;

void check(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

template<class Done>
void wait(Done done)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    check(done(), "team model transport timed out");
}

void rejected(const Task& task, pr::ErrorCode code)
{
    wait([&] { return task.isReady(); });
    const auto result = task.tryResult();
    check(!result->hasValue() && result->error().code == code, "unexpected team model error");
}

struct Fixture {
    const QString text = QStringLiteral("  同一份获准文字。\nOriginal current text.  ");
    const QString instructions = QStringLiteral("按主题总结本轮文字，保留不确定性。");
    const ModelConfig config{ModelProvider::Vllm, QStringLiteral("local-fixture"),
        QUrl(QStringLiteral("http://127.0.0.1:8000/v1/chat/completions")), true};
    TeamTextIdentity identity;

    explicit Fixture(const QString& parent = QStringLiteral("team-parent"))
        : identity{{QStringLiteral("history"), QStringLiteral("conversation"), QStringLiteral("workspace"),
                    QStringLiteral("task"), parent}, QLatin1String(teamTextDefinitionId),
                   skillPresetId(QStringLiteral("loom.summary"), QStringLiteral("1.0.0"), QString(64, QLatin1Char('a')), instructions),
                   teamTextInputDigest(text), {}}
    {
        identity.modelBindingSha256 = teamTextModelBindingDigest(identity, QStringLiteral("vllm"), config.model,
            config.endpoint.toString(QUrl::FullyEncoded));
        check(validTeamTextIdentity(identity), "team model fixture identity is invalid");
    }

    TeamTextModelRequest forRole(TeamTextRole role) const
    {
        return {{identity, role, teamTextChildId(identity, role)}, role == TeamTextRole::Summarizer ? instructions : QString{}};
    }

    unsigned verifyWire(const ModelRequest& request) const
    {
        check(request.config.provider == config.provider && request.config.model == config.model &&
              request.config.endpoint == config.endpoint && request.approvedEndpoint == config.endpoint &&
              !request.config.imageInputEnabled, "team request changed its approved local route");
        check(request.output == ModelOutput::Text && request.messages.size() == 2 && request.tools.isEmpty() &&
              request.materials.isEmpty() && request.materialIds.isEmpty() && !request.image,
              "team request attached a tool, image, or history");
        const auto& system = request.messages.at(0);
        const auto& user = request.messages.at(1);
        check(system.role == "system" && system.toolCalls.isEmpty() && system.toolCallId.isEmpty() &&
              user.role == "user" && user.content == text && user.toolCalls.isEmpty() && user.toolCallId.isEmpty(),
              "team model request changed the original user text");
        if (system.content == QStringLiteral("Review only the text in the next user message. In the user's language, "
                "give a concise assessment, identify issues supported by the text, and suggest specific improvements. "
                "If the text is insufficient, say what is missing.")) return reviewBit;
        check(system.content == QStringLiteral("Apply the selected skill instructions to the current user message. "
              "Follow the user's requested language and format.\n\n") + instructions, "unexpected team role instructions");
        return summaryBit;
    }
};

struct RoleOutput {
    std::shared_ptr<TeamTextModelReply> reply = std::make_shared<TeamTextModelReply>();
    std::shared_ptr<ModelUsage> usage = std::make_shared<ModelUsage>();
};

Task send(ModelDispatch& dispatch, const Fixture& fixture, TeamTextRole role, const RoleOutput& result,
          pr::CancellationToken stop = {}, std::function<bool()> permission = [] { return true; },
          pr::CancellationToken parentStop = {})
{
    return dispatch.generateTeamTextRole(fixture.forRole(role), fixture.text, fixture.config, std::move(stop),
        result.reply, result.usage, std::move(permission), std::move(parentStop));
}

void parallelRoleCalls()
{
    const Fixture fixture;
    std::atomic_uint entered{0}, unblock{0};
    std::atomic_int invocations{0};
    ModelDispatch dispatch([&](const ModelRequest& request, const Cancelled& stopped, const TextDelta& delta) -> ModelResult {
        const auto role = fixture.verifyWire(request);
        ++invocations;
        entered.fetch_or(role);
        while (!(unblock.load() & role) && !stopped()) QThread::msleep(1);
        if (stopped()) return {ModelStatus::Cancelled, {}, {}, {}};
        delta(QStringLiteral("unpublished draft"));
        return {ModelStatus::Completed, {}, role == reviewBit ? QStringLiteral("review result") : QStringLiteral("summary result"),
            {}, role == reviewBit ? TokenCounts{17, 3, 20} : TokenCounts{19, 5, 24}};
    }, nullptr);
    RoleOutput review, summary, duplicate;
    const auto reviewing = send(dispatch, fixture, TeamTextRole::Reviewer, review);
    const auto summarizing = send(dispatch, fixture, TeamTextRole::Summarizer, summary);
    wait([&] { return entered == (reviewBit | summaryBit); });
    check(!reviewing.isReady() && !summarizing.isReady(), "both team roles did not overlap in transport");
    rejected(send(dispatch, fixture, TeamTextRole::Reviewer, duplicate), pr::ErrorCode::ConfigConflict);
    rejected(dispatch.generate({fixture.identity.owner.runId}, {}, std::make_shared<ModelReply>()), pr::ErrorCode::InvalidArgument);
    rejected(dispatch.generate({fixture.forRole(TeamTextRole::Summarizer).child.childId}, {}, std::make_shared<ModelReply>()),
             pr::ErrorCode::InvalidArgument);

    unblock.fetch_or(summaryBit);
    wait([&] { return summarizing.isReady(); });
    check(summarizing.tryResult()->hasValue() && !reviewing.isReady() &&
          validTeamTextModelReply(fixture.forRole(TeamTextRole::Summarizer).child, *summary.reply) &&
          summary.reply->text == "summary result" && summary.usage->completedCalls == 1 &&
          summary.usage->reportedCalls == 1 && summary.usage->totalTokens == 24,
          "summary did not independently settle its own reply and usage");

    unblock.fetch_or(reviewBit);
    wait([&] { return reviewing.isReady(); });
    check(reviewing.tryResult()->hasValue() && invocations == 2 &&
          validTeamTextModelReply(fixture.forRole(TeamTextRole::Reviewer).child, *review.reply) &&
          review.reply->text == "review result" && review.usage->completedCalls == 1 && review.usage->reportedCalls == 1 &&
          review.usage->inputTokens == 17 && review.usage->outputTokens == 3 && review.usage->totalTokens == 20 &&
          dispatch.usage(fixture.identity.owner.runId).completedCalls == 0,
          "review reply or usage leaked into the generic parent slot");
}

void invalidTeamInputsAndOutputs()
{
    const Fixture fixture;
    enum class Reply { Tools, Empty, Malformed, Failure };
    std::atomic<Reply> mode{Reply::Tools};
    std::atomic_int calls{0};
    ModelDispatch dispatch([&](const ModelRequest& request, const Cancelled&, const TextDelta&) -> ModelResult {
        fixture.verifyWire(request);
        ++calls;
        switch (mode.load()) {
        case Reply::Tools: return {ModelStatus::Completed, {}, "result", QJsonArray{QJsonObject{{"id", "tool"}}}, TokenCounts{2, 1, 3}};
        case Reply::Empty: return {ModelStatus::Completed, {}, " ", {}, TokenCounts{2, 1, 3}};
        case Reply::Malformed: return {ModelStatus::Completed, {}, QString(QChar(0xd800)), {}, TokenCounts{2, 1, 3}};
        case Reply::Failure: return {ModelStatus::Failed, "fixture failure", {}, {}, TokenCounts{2, 1, 3}};
        }
        return {ModelStatus::Failed, "unknown test reply", {}, {}};
    }, nullptr);
    RoleOutput output;
    const auto valid = fixture.forRole(TeamTextRole::Reviewer);
    const auto attempt = [&](const TeamTextModelRequest& request, const QString& text, const ModelConfig& config) {
        return dispatch.generateTeamTextRole(request, text, config, {}, output.reply, output.usage, [] { return true; }, {});
    };
    auto foreign = valid;
    foreign.child.childId = fixture.forRole(TeamTextRole::Summarizer).child.childId;
    rejected(attempt(foreign, fixture.text, fixture.config), pr::ErrorCode::InvalidArgument);
    rejected(attempt(valid, fixture.text.trimmed(), fixture.config), pr::ErrorCode::InvalidArgument);
    auto changed = fixture.config;
    changed.model = "other-model";
    rejected(attempt(valid, fixture.text, changed), pr::ErrorCode::InvalidArgument);
    changed = fixture.config;
    changed.endpoint.setPort(8010);
    rejected(attempt(valid, fixture.text, changed), pr::ErrorCode::InvalidArgument);
    auto summary = fixture.forRole(TeamTextRole::Summarizer);
    summary.instructions += " changed";
    rejected(attempt(summary, fixture.text, fixture.config), pr::ErrorCode::InvalidArgument);
    rejected(send(dispatch, fixture, TeamTextRole::Reviewer, output, {}, [] { return false; }), pr::ErrorCode::OperationCancelled);
    check(calls == 0, "an invalid or unapproved team request reached transport");

    for (const auto result : {Reply::Tools, Reply::Empty, Reply::Malformed, Reply::Failure}) {
        mode = result;
        const Fixture next(QStringLiteral("reply-%1").arg(static_cast<int>(result)));
        rejected(send(dispatch, next, TeamTextRole::Reviewer, output),
                 result == Reply::Failure ? pr::ErrorCode::CallbackFailed : pr::ErrorCode::AbiProtocol);
        check(output.reply->text.isEmpty() && output.reply->child.childId.isEmpty() && output.usage->completedCalls == 0 &&
              output.usage->reportedCalls == 0, "invalid team output published a reply or usage");
    }
    check(calls == 4, "invalid output cases did not execute exactly their own calls");
}

enum class CancelRoute { Permission, RoleToken, ParentToken };

void cancellationAndDrain(CancelRoute cancelRoute)
{
    const Fixture fixture;
    std::atomic_uint entered{0}, stopped{0}, allowExit{0};
    bool reviewPermission = true;
    ModelDispatch dispatch([&](const ModelRequest& request, const Cancelled& cancel, const TextDelta&) -> ModelResult {
        const auto role = fixture.verifyWire(request);
        entered.fetch_or(role);
        while (!cancel() && !(allowExit.load() & role)) QThread::msleep(1);
        if (cancel()) stopped.fetch_or(role);
        while (!(allowExit.load() & role)) QThread::msleep(1);
        return {ModelStatus::Completed, {}, "late output", {}, TokenCounts{2, 1, 3}};
    }, nullptr);
    struct AllowExitOnError {
        std::atomic_uint& gate;
        ~AllowExitOnError() { gate = reviewBit | summaryBit; }
    } allowExitOnError{allowExit};

    RoleOutput review, summary;
    pr::CancellationSource roleStop, parentStop;
    const auto reviewing = send(dispatch, fixture, TeamTextRole::Reviewer, review, roleStop.token(),
        [&] { return reviewPermission; }, parentStop.token());
    const auto summarizing = send(dispatch, fixture, TeamTextRole::Summarizer, summary, {}, [] { return true; }, parentStop.token());
    wait([&] { return entered == (reviewBit | summaryBit); });
    switch (cancelRoute) {
    case CancelRoute::Permission: reviewPermission = false; break;
    case CancelRoute::RoleToken: roleStop.requestCancel(); break;
    case CancelRoute::ParentToken: parentStop.requestCancel(); break;
    }
    const auto firstStopped = cancelRoute == CancelRoute::ParentToken ? (reviewBit | summaryBit) : reviewBit;
    wait([&] { return stopped == firstStopped; });
    check(!reviewing.isReady() && !summarizing.isReady(), "team cancellation skipped worker drain");

    const auto retired = dispatch.shutdown();
    wait([&] { return stopped == (reviewBit | summaryBit); });
    check(!retired.isReady(), "shutdown released two active team workers");
    allowExit.fetch_or(summaryBit);
    rejected(summarizing, pr::ErrorCode::OperationCancelled);
    check(!retired.isReady() && !reviewing.isReady(), "shutdown settled before both team workers drained");
    allowExit.fetch_or(reviewBit);
    rejected(reviewing, pr::ErrorCode::OperationCancelled);
    wait([&] { return retired.isReady(); });
    check(retired.tryResult()->hasValue() && review.reply->text.isEmpty() && summary.reply->text.isEmpty() &&
          review.usage->completedCalls == 0 && summary.usage->completedCalls == 0, "late team replies escaped revocation or retirement");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        parallelRoleCalls();
        invalidTeamInputsAndOutputs();
        cancellationAndDrain(CancelRoute::Permission);
        cancellationAndDrain(CancelRoute::RoleToken);
        cancellationAndDrain(CancelRoute::ParentToken);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
