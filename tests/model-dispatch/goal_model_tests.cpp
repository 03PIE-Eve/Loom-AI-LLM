#include "model_dispatch.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;

void check(bool condition, const char* reason)
{
    if (!condition) throw std::runtime_error(reason);
}

bool completed(const Task& task)
{
    QElapsedTimer timer;
    timer.start();
    while (!task.isReady() && timer.elapsed() < 65000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    check(task.isReady(), "Goal model task did not settle");
    return task.tryResult()->hasValue();
}

void test(bool live)
{
    const ModelConfig config{ModelProvider::Vllm, qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"),
        QUrl(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()))};
    const GoalRoundId round{"run", "goal", 2, 4};
    const QString objective = "Repeat the code word from the immediately preceding report, then complete the objective.";
    const QStringList prior = live ? QStringList{"The code word is SILVER."} :
        QStringList{QString(512, 'x'), QString(8192, 'y'), QString(8192, 'z')};
    std::atomic_int calls{0};
    std::atomic_bool invalid{false};
    ModelDispatch model([&](const ModelRequest& request, const Cancelled& cancel, const TextDelta& delta) {
        ++calls;
        check(request.config.model == config.model && request.approvedEndpoint == config.endpoint &&
              request.config.endpoint == config.endpoint, "Model destination differed from goal admission");
        check(request.output == ModelOutput::GoalRound && request.messages.size() == 2 &&
              request.messages.first().role == "system" && request.messages.last().role == "user" &&
              request.tools.isEmpty() && request.materials.isEmpty() && request.materialIds.isEmpty(),
              "Goal request included data or tools outside its admission");
        const auto input = QJsonDocument::fromJson(request.messages.last().content.toUtf8()).object();
        const auto reports = input.value("previous_reports").toArray();
        check(input.size() == 3 && input.value("objective") == objective && input.value("round").toInt() == round.number &&
              reports.size() == (live ? 1 : 2) && reports.first().toString() == prior.at(live ? 0 : 1) &&
              reports.last().toString() == prior.last(), "Goal request mixed revisions or lost the most recent reports");
        if (live) return runModel(request, cancel, delta);
        const auto text = invalid ? QStringLiteral(R"({"report":"forged","disposition":"invented"})") :
                                    QStringLiteral(R"({"report":"SILVER","disposition":"complete"})");
        return ModelResult{ModelStatus::Completed, {}, text, {}, TokenCounts{30, 8, 38}};
    }, nullptr);
    const auto output = std::make_shared<GoalRoundReply>();
    pr::CancellationSource stop;
    check(model.admitGoal(round, config, objective, prior, stop.token()), "Valid goal did not admit");
    check(!model.admitGoal(round, config, objective, prior, {}), "Goal admission allowed duplicate RunId");
    auto foreign = round;
    ++foreign.revision;
    check(!completed(model.evaluate(foreign, {}, output)) &&
          !completed(model.generate({round.runId}, {}, std::make_shared<ModelReply>())) && calls == 0,
          "Mismatched or legacy port bypassed goal admission");
    check(completed(model.evaluate(round, {}, output)) && output->report.contains("SILVER", Qt::CaseInsensitive) &&
          output->disposition == GoalDisposition::Complete && model.matchesGoalReply(round, *output),
          "Valid structured report did not settle");
    check(!model.matchesGoalReply(foreign, *output) &&
          !model.matchesGoalReply(round, {output->report, GoalDisposition::Continue}) &&
          !completed(model.evaluate(round, {}, output)) && calls == 1 && model.usage(round.runId).completedCalls == 1,
          "Verdict was reusable, unbound to admission, or not counted");
    model.release(round.runId);
    check(!model.matchesGoalReply(round, *output), "Released goal left a committable report");
    if (!live) {
        invalid = true;
        auto next = round;
        next.runId = "invalid";
        check(model.admitGoal(next, config, objective, prior, {}) &&
              !completed(model.evaluate(next, {}, output)) && !model.matchesGoalReply(next, *output),
              "Unexpected model disposition was accepted");
        auto wrong = config;
        wrong.endpoint = QUrl("http://remote.invalid/v1/chat/completions");
        next.runId = "nonlocal";
        check(!model.admitGoal(next, wrong, objective, prior, {}), "Nonlocal goal endpoint approved");
        stop.requestCancel();
        check(!model.admitGoal(next, config, objective, prior, stop.token()) && calls == 2,
              "Cancelled owner admitted model work");
    }
    check(completed(model.shutdown()), "Goal model owner did not drain");
}

QJsonObject tool(const QString& id, const QString& name, const QString& arguments = "{}")
{
    return {{"id", id}, {"type", "function"}, {"function", QJsonObject{{"name", name}, {"arguments", arguments}}}};
}

QStringList offeredTools(const ModelRequest& request)
{
    QStringList names;
    for (const auto& value : request.tools) {
        const auto definition = value.toObject().value("function").toObject();
        const auto parameters = definition.value("parameters").toObject();
        check(parameters.value("type") == "object" && parameters.value("properties").isObject() &&
              parameters.value("properties").toObject().isEmpty() && parameters.value("additionalProperties") == false,
              "Goal tool schema allowed arguments");
        names.append(definition.value("name").toString());
    }
    return names;
}

QJsonObject verifyToolTurn(const ModelRequest& request, int index, const QJsonObject& original, const QString& originalText)
{
    const auto& assistant = request.messages.at(index);
    const auto& result = request.messages.at(index + 1);
    check(assistant.role == "assistant" && assistant.content == originalText && assistant.toolCalls == QJsonArray{original} &&
          result.role == "tool" && result.toolCallId == original.value("id").toString(),
          "Goal continuation changed the original provider turn or call ID");
    return QJsonDocument::fromJson(result.content.toUtf8()).object();
}

void testGoalControl()
{
    const ModelConfig config{ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    const GoalControlScope scope{"history-1", "conversation-1", "workspace-1", "attempt-1", {"control-run", "goal-1", 2, 2}};
    const GoalControlSnapshot snapshot{"Read the current goal and pause after reporting.", 4};
    const QStringList prior{"First report"};
    const auto rawRead = tool("Call.Read-Full.001", getCurrentGoalToolName, " {\n\t } ");
    const auto rawPause = tool("Call.Pause-Full.021", proposeGoalPauseToolName);
    const QString readText = "Reading the admitted goal.";
    const QString pauseText = "Requesting a pause.";
    const GoalRoundReply expectedReply{"Verified progress.", GoalDisposition::Continue};
    std::atomic_int calls{0};
    ModelDispatch model([&](const ModelRequest& request, const Cancelled&, const TextDelta&) -> ModelResult {
        const auto stage = ++calls;
        check(request.config.model == config.model && request.config.endpoint == config.endpoint &&
              request.approvedEndpoint == config.endpoint && request.output == ModelOutput::GoalControl &&
              request.messages.size() == 2 * stage && request.materials.isEmpty() && request.materialIds.isEmpty() &&
              !request.image && request.messages.at(0).role == "system" && request.messages.at(1).role == "user",
              "Goal control did not keep the admitted destination or collected extra context");
        const auto goal = QJsonDocument::fromJson(request.messages.at(1).content.toUtf8()).object();
        check(goal == QJsonObject{{"objective", snapshot.objective}, {"round", scope.round.number},
                                  {"previous_reports", QJsonArray{prior.first()}}}, "Goal prompt changed across steps");
        const auto offered = offeredTools(request);
        if (stage == 1) {
            check(offered == QStringList{getCurrentGoalToolName, proposeGoalPauseToolName}, "Initial goal offers changed");
            return {ModelStatus::Completed, {}, readText, {rawRead}, TokenCounts{25, 5, 30}};
        }
        check(verifyToolTurn(request, 2, rawRead, readText) ==
                  QJsonObject{{"objective", snapshot.objective}, {"round_limit", snapshot.roundLimit},
                              {"round", scope.round.number}, {"status", "running"}}, "Read payload leaked scope or changed values");
        if (stage == 2) {
            check(offered == QStringList{proposeGoalPauseToolName}, "Read remained available in the second step");
            return {ModelStatus::Completed, {}, pauseText, {rawPause}, TokenCounts{32, 6, 38}};
        }
        check(stage == 3 && offered.isEmpty() && verifyToolTurn(request, 4, rawPause, pauseText) ==
                  QJsonObject{{"status", "proposed"}}, "Accepted pause left tools or exposed owner data");
        return {ModelStatus::Completed, {}, R"({"report":"Verified progress.","disposition":"continue"})", {},
                TokenCounts{42, 7, 49}};
    }, nullptr);

    const auto output = std::make_shared<GoalControlStepReply>(GoalRoundReply{"untouched", GoalDisposition::Blocked});
    check(model.admitGoalControl(scope, config, snapshot, prior, {}) &&
          !model.admitGoalControl(scope, config, snapshot, prior, {}), "Goal control freeze was missing or replaceable");
    const GoalControlStep first{scope, 1, {}};
    auto foreign = first;
    foreign.scope.attemptId += "-other";
    check(!completed(model.generateGoalControl(foreign, {}, output)) &&
          !completed(model.generate({scope.round.runId}, {}, std::make_shared<ModelReply>())) &&
          !completed(model.evaluate(scope.round, {}, std::make_shared<GoalRoundReply>())) && calls == 0,
          "A mismatched attempt or legacy model port dispatched a control step");
    const auto firstTask = model.generateGoalControl(first, {}, output);
    check(!completed(model.generateGoalControl(first, {}, output)) && completed(firstTask), "First control step could replay");
    const auto read = std::get<GoalControlCall>(*output);
    check(read.modelCallId == rawRead.value("id").toString() && read.action == GoalControlAction::ReadCurrent,
          "The gateway changed the read provider ID or action");
    GoalControlReceipt readReceipt;
    auto wrong = read;
    wrong.modelCallId.chop(1);
    check(!model.resolveGoalControl(wrong, snapshot, {}, readReceipt) && readReceipt.call.modelCallId.isEmpty() &&
          !model.resolveGoalControl(read, {snapshot.objective, snapshot.roundLimit + 1}, {}, readReceipt) &&
          !completed(model.generateGoalControl({scope, 2, GoalControlReceipt{read, snapshot}}, {}, output)) && calls == 1,
          "An invented or truncated call, changed limit, or unresolved read was accepted");
    check(model.resolveGoalControl(read, snapshot, {}, readReceipt) && !model.resolveGoalControl(read, snapshot, {}, readReceipt),
          "Issued read was unavailable or executable twice");
    auto tampered = readReceipt;
    tampered.snapshot->objective += " altered";
    check(!completed(model.generateGoalControl({scope, 2, tampered}, {}, output)) &&
          completed(model.generateGoalControl({scope, 2, readReceipt}, {}, output)), "Forged or valid read receipt handled incorrectly");
    const auto pause = std::get<GoalControlCall>(*output);
    GoalControlReceipt pauseReceipt;
    check(pause.modelCallId == rawPause.value("id").toString() && pause.action == GoalControlAction::ProposePause &&
          model.resolveGoalControl(pause, snapshot, {}, pauseReceipt) && !pauseReceipt.snapshot &&
          !model.matchesGoalControlReply(scope, {expectedReply, pause}), "A pause proposal was final before the verified report");
    check(completed(model.generateGoalControl({scope, 3, pauseReceipt}, {}, output)), "Goal control final report failed");
    const auto report = std::get<GoalRoundReply>(*output);
    const auto usage = model.usage(scope.round.runId);
    check(model.matchesGoalControlReply(scope, {report, pause}) && !model.matchesGoalControlReply(scope, {report, {}}) &&
          !model.matchesGoalControlReply(scope, {expectedReply, wrong}) &&
          !model.matchesGoalControlReply(foreign.scope, {report, pause}) &&
          !model.matchesGoalControlReply(scope, {{"Clearly altered", report.disposition}, pause}) &&
          !completed(model.generateGoalControl({scope, 3, pauseReceipt}, {}, output)) && calls == 3 &&
          usage.completedCalls == 3 && usage.reportedCalls == 3 && usage.totalTokens == 117,
          "Final result omitted or rewrote its proposal, was reusable, or did not aggregate model usage");
    model.release(scope.round.runId);
    check(!model.matchesGoalControlReply(scope, {report, pause}), "Released goal retained a final report");
}

void testRejectedGoalControl()
{
    const ModelConfig config{ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    GoalControlScope scope{"history", "conversation", {}, "attempt", {"run", "goal", 1, 1}};
    const GoalControlSnapshot snapshot{"An objective", 2};
    const GoalRoundReply final{"A complete report", GoalDisposition::Complete};
    const auto read = tool("provider-1", getCurrentGoalToolName);
    const auto pause = tool("provider-1", proposeGoalPauseToolName);
    auto wrongType = read;
    wrongType.insert("type", "extension");
    const QVector<QJsonArray> invalid{
        {read, tool("provider-2", proposeGoalPauseToolName)}, {wrongType}, {tool({}, getCurrentGoalToolName)},
        {tool("provider-1", getCurrentGoalToolName, R"({"objective":"other"})")},
        {tool("provider-1", getCurrentGoalToolName, QString(QChar(0xfeff)) + "{}")},
        {tool("provider-1", "read_workspace")}, {tool("provider-1", getCurrentGoalToolName, "{ ")}};
    QJsonArray response;
    std::atomic_bool cancelLate{false}, insideWorker{false};
    ModelDispatch model([&](const ModelRequest&, const Cancelled& cancelled, const TextDelta&) -> ModelResult {
        if (cancelLate) {
            insideWorker = true;
            while (!cancelled()) QThread::msleep(1);
        }
        return {ModelStatus::Completed, {}, R"({"report":"A complete report","disposition":"complete"})", response};
    }, nullptr);
    const auto output = std::make_shared<GoalControlStepReply>(GoalRoundReply{"untouched", GoalDisposition::Blocked});
    auto unchanged = [&] { return std::get<GoalRoundReply>(*output).report == "untouched"; };
    for (const auto& invalidCalls : invalid) {
        response = invalidCalls;
        scope.round.runId += "a";
        check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
              !completed(model.generateGoalControl({scope, 1, {}}, {}, output)) && unchanged() &&
              !completed(model.generateGoalControl({scope, 1, {}}, {}, output)) &&
              !model.matchesGoalControlReply(scope, {final, {}}), "Invalid response published or retried a control step");
    }
    scope.round.runId = "read-then-replay-id";
    response = {read};
    check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
          completed(model.generateGoalControl({scope, 1, {}}, {}, output)), "Test read was not accepted");
    GoalControlReceipt receipt;
    check(model.resolveGoalControl(std::get<GoalControlCall>(*output), snapshot, {}, receipt), "Canonical test read failed");
    response = {pause};
    *output = GoalRoundReply{"untouched", GoalDisposition::Blocked};
    check(!completed(model.generateGoalControl({scope, 2, receipt}, {}, output)) && unchanged(),
          "A second tool reused the earlier provider call ID");

    scope.round.runId = "pause-first";
    check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
          completed(model.generateGoalControl({scope, 1, {}}, {}, output)), "Goal could not propose pause first");
    const auto proposed = std::get<GoalControlCall>(*output);
    check(model.resolveGoalControl(proposed, snapshot, {}, receipt), "First-step pause could not resolve");
    *output = GoalRoundReply{"untouched", GoalDisposition::Blocked};
    check(!completed(model.generateGoalControl({scope, 2, receipt}, {}, output)) && unchanged() &&
          !model.matchesGoalControlReply(scope, {final, proposed}), "Tools remained callable after accepted pause");

    scope.round.runId = "direct-final";
    response = {};
    check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
          completed(model.generateGoalControl({scope, 1, {}}, {}, output)) &&
          model.matchesGoalControlReply(scope, {final, {}}), "Control round could not report directly with tools available");
    auto invented = proposed;
    invented.scope = scope;
    check(!model.matchesGoalControlReply(scope, {final, invented}), "A pause was added to a tool-free result");

    scope.round.runId = "cancel-late";
    cancelLate = true;
    response = {pause};
    *output = GoalRoundReply{"untouched", GoalDisposition::Blocked};
    check(model.admitGoalControl(scope, config, snapshot, {}, {}), "Cancellation fixture failed to admit");
    const auto task = model.generateGoalControl({scope, 1, {}}, {}, output);
    QElapsedTimer timer;
    timer.start();
    while (!insideWorker && timer.elapsed() < 1000) QThread::msleep(1);
    model.release(scope.round.runId);
    check(insideWorker && !completed(task) && unchanged() &&
          !model.resolveGoalControl({scope, 1, "provider-1", GoalControlAction::ProposePause}, snapshot, {}, receipt) &&
          !model.matchesGoalControlReply(scope, {final, {}}), "Retired run published a late valid tool proposal");
    check(completed(model.shutdown()), "Goal control shutdown did not drain");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        const bool live = app.arguments().contains("live");
        test(live);
        if (!live) {
            testGoalControl();
            testRejectedGoalControl();
        }
        return 0;
    }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
