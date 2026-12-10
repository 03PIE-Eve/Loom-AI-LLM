#include "model_dispatch.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDebug>
#include <QThread>
#include <atomic>
#include <stdexcept>

using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)

template<class T> static void wait(T ready)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    CHECK(ready());
}

static void materials(bool allow, bool measureContinuation = false)
{
    const QByteArray bytes("snapshot body");
    Material mat{"M", "readme.md", bytes, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()};
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "test", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"user", "analyze"}};
    baseline.materialIds = QStringList{"M"};
    QJsonObject function{{"name", "read_material"}, {"arguments", "{\"materialId\":\"M\"}"}};
    QJsonObject call{{"type", "function"}, {"id","call-1"}, {"function",function}};
    std::atomic<int> invoked{0};
    std::atomic<int> measured{0};
    // An in-memory provider records exactly what the remote transport would see.
    ModelDispatch dispatch([&](const ModelRequest& req, const Cancelled&, const TextDelta& delta) -> ModelResult {
        ++invoked;
        if (req.messages.last().role == "user") return {ModelStatus::Completed, {}, {}, {call}, TokenCounts{10, 4, 14}};
        if (req.messages.last().content != "snapshot body") return {ModelStatus::Failed, "Wrong material"};
        delta("report");
        return {ModelStatus::Completed, {}, "report", {}};
    }, [&](const ModelRequest& req, const Cancelled&) -> std::optional<ModelTokenBudget> {
        ++measured;
        CHECK(req.materialIds == QStringList{"M"} && req.messages.size() == 3);
        CHECK(req.messages.at(0).content == "analyze" && req.messages.at(1).toolCalls == QJsonArray{call});
        CHECK(req.messages.at(2).role == "tool" && req.messages.at(2).toolCallId == "call-1" && req.messages.at(2).content == "snapshot body");
        return ModelTokenBudget{14, 128};
    }, nullptr);
    dispatch.admit("run", baseline, {mat}, allow ? QSet<QString>{"M"} : QSet<QString>{}, {}, {}, {}, {}, {}, true);
    ModelStep step{"run", {}, {{"read_material", "g1", {{"name", "read_material"}}}}, {}, {}};
    auto output = std::make_shared<ModelReply>();
    auto spoof = step;
    spoof.continuation = {QJsonObject{{"role", "assistant"}, {"content","private"}}};
    CHECK(!dispatch.generate(spoof, {}, output).tryResult()->hasValue() && invoked == 0);
    auto task = dispatch.generate(step, {}, output);
    wait([&] { return task.isReady(); });
    CHECK(task.tryResult()->hasValue() && invoked == 1);
    QJsonObject assistant{{"role", "assistant"}, {"content", output->text}, {"tool_calls", output->toolCalls}};
    QJsonObject result{{"role","tool"}, {"tool_call_id","call-1"}, {"content","snapshot body"}};
    step.continuation = {assistant, result};
    step.referencedMaterials = QStringList{"M"};
    CHECK(!dispatch.generate(step, {}, output).tryResult()->hasValue() && invoked == 1);
    auto metadata = mat;
    metadata.bytes.clear();
    CHECK(!dispatch.prepare("run", "bad", mat).hasValue());
    CHECK(!dispatch.prepare("other-run", "read", metadata).hasValue());
    metadata.sha256 = "forged";
    CHECK(!dispatch.prepare("run", "bad", metadata).hasValue());
    metadata.sha256 = mat.sha256;
    auto ticket = dispatch.prepare("run", "read", metadata);
    CHECK(ticket.hasValue() && !ticket.value().isEmpty());
    CHECK(dispatch.materialApprovalLabel("run", "read").contains(QString::fromLatin1(mat.sha256)));
    CHECK(!dispatch.prepare("run", "duplicate", metadata).hasValue());
    CHECK(!dispatch.checkout("run", "read", ticket.value()).hasValue());
    CHECK(!dispatch.approveMaterial("other-run", "read", true));
    CHECK(dispatch.approveMaterial("run", "read", true));
    CHECK(!dispatch.checkout("run", "read", "forged").hasValue());
    auto snapshot = dispatch.checkout("run", "read", ticket.value());
    CHECK(snapshot.hasValue() && snapshot.value().bytes == bytes);
    CHECK(!dispatch.checkout("run", "read", ticket.value()).hasValue());

    auto forged = step;
    auto message = result; message["content"] = "unknown private bytes";
    forged.continuation = {assistant, message};
    CHECK(!dispatch.generate(forged, {}, output).tryResult()->hasValue() && invoked == 1);
    message = assistant; message["content"] = "sensitive assistant history";
    forged.continuation = {message, result};
    CHECK(!dispatch.generate(forged, {}, output).tryResult()->hasValue() && invoked == 1);
    forged = step; forged.referencedMaterials.clear();
    CHECK(!dispatch.generate(forged, {}, output).tryResult()->hasValue() && invoked == 1);
    bool owner = false;
    const auto delta = [&](const QString& part) {
        owner = QThread::currentThread() == dispatch.thread() && part == "report";
    };
    if (measureContinuation) {
        auto budget = std::make_shared<AgentContextMeasurement>();
        CHECK(!dispatch.measure(forged, 0, budget).tryResult()->hasValue() && measured == 0);
        auto measurement = dispatch.measure(step, 0, budget);
        wait([&] { return measurement.isReady(); });
        CHECK(measurement.tryResult()->hasValue() && budget->promptTokens == 14 && !budget->preparedCall.isEmpty() && measured == 1);
        task = dispatch.generateMeasured("run", budget->preparedCall, {}, delta, output);
    } else {
        task = dispatch.generate(step, delta, output);
    }
    wait([&] { return task.isReady(); });
    CHECK(task.tryResult()->hasValue() == allow);
    CHECK(invoked == (allow ? 2 : 1));
    CHECK(owner == allow);
    if (allow) CHECK(output->text == "report");
    const auto counts = dispatch.usage("run");
    CHECK(counts.completedCalls == (allow ? 2 : 1) && counts.reportedCalls == 1 &&
          counts.inputTokens == 10 && counts.outputTokens == 4 && counts.totalTokens == 14);
    dispatch.release("run");
    CHECK(!dispatch.generate(step, {}, output).tryResult()->hasValue());
}

static void concurrent()
{
    ModelDispatch dispatch;
    ModelRequest request;
    request.messages = {{"user", QString(100, 'A')}};
    dispatch.admit("a", request, {}, {}, {});
    request.messages = {{"user", "second"}};
    dispatch.admit("b", request, {}, {}, {});
    auto a = std::make_shared<ModelReply>();
    auto b = std::make_shared<ModelReply>();
    int deltas = 0;
    auto one = dispatch.generate({"a"}, [&](const QString&) { ++deltas; dispatch.release("a"); }, a);
    CHECK(!dispatch.generate({"a"}, {}, a).tryResult()->hasValue());
    QString content;
    auto two = dispatch.generate({"b"}, [&](const QString& text) { content += text; }, b);
    wait([&] { return one.isReady() && two.isReady(); });
    CHECK(deltas == 1 && one.tryResult()->error().code == pr::ErrorCode::OperationCancelled);
    CHECK(two.tryResult()->hasValue() && content == b->text && content.contains("second"));

    dispatch.admit("c", request, {}, {}, {});
    auto three = dispatch.generate({"c"}, {}, b);
    auto stopped = dispatch.shutdown();
    wait([&] { return stopped.isReady() && three.isReady(); });
    CHECK(stopped.tryResult()->hasValue() && three.tryResult()->error().code == pr::ErrorCode::OperationCancelled);
}

static void sourceBoundaries()
{
    Material mat{"M", "empty.txt", {}, QCryptographicHash::hash({}, QCryptographicHash::Sha256).toHex()};
    QJsonObject fn{{"name", "read_material"}, {"arguments", "{\"materialId\":\"M\"}"}};
    QJsonObject call{{"id", "id"}, {"type", "function"}, {"function", fn}};
    bool duplicate = true;
    ModelDispatch dispatch([&](const ModelRequest&, const Cancelled&, const TextDelta&) {
        return ModelResult{ModelStatus::Completed, {}, {}, duplicate ? QJsonArray{call, call} : QJsonArray{call}};
    }, nullptr);
    ModelRequest request;
    request.materialIds = QStringList{"M"};
    pr::CancellationSource cancel;
    dispatch.admit("run", request, {mat}, {}, cancel.token());
    ModelStep step{"run", {}, {{"read_material", "g", {{"name","read_material"}}}}};
    auto generate = [&](ModelStep s) {
        auto pending = dispatch.generate(s, {}, std::make_shared<ModelReply>());
        wait([&] { return pending.isReady(); });
        return pending.tryResult()->hasValue();
    };
    CHECK(!generate(step) && !dispatch.prepare("run", "read", mat).hasValue());
    duplicate = false;
    CHECK(!generate({"run"}) && !dispatch.prepare("run", "read", mat).hasValue());
    CHECK(generate(step));
    auto token = dispatch.prepare("run", "read", mat);
    CHECK(token.hasValue() && dispatch.approveMaterial("run", "read", true));
    cancel.requestCancel();
    CHECK(dispatch.materialApprovalLabel("run", "read").isEmpty());
    CHECK(!dispatch.checkout("run", "read", token.value()).hasValue());
    dispatch.release("run");
    dispatch.admit("run", request, {mat}, {}, {});
    CHECK(generate(step));
    auto replacement = dispatch.prepare("run", "read", mat);
    CHECK(replacement.hasValue() && dispatch.approveMaterial("run", "read", true));
    CHECK(!dispatch.checkout("run", "read", token.value()).hasValue());
    CHECK(dispatch.checkout("run", "read", replacement.value()).hasValue());
}

static void plans()
{
    ModelDispatch dispatch;
    ModelRequest request;
    request.messages = {{"user", R"({"steps":[{"text":"Collect test records"},{"text":"Review the results"}]})"}};
    auto reply = std::make_shared<PlanReply>();
    auto plan = [&](const QString& run) {
        auto result = dispatch.plan(run, {}, reply);
        wait([&] { return result.isReady(); });
        return result.tryResult()->hasValue();
    };
    dispatch.admit("ordinary", request, {}, {}, {});
    CHECK(!plan("ordinary"));
    dispatch.admit("plan", request, {}, {}, {}, "plan");
    CHECK(!dispatch.generate({"plan"}, {}, std::make_shared<ModelReply>()).tryResult()->hasValue());
    CHECK(plan("plan") && reply->steps.size() == 2 && reply->steps.last().text == "Review the results");
    CHECK(!plan("plan"));
    request.messages.last().content = R"({"steps":[{"text":"One"},{"text":"One"}]})";
    dispatch.admit("duplicate", request, {}, {}, {}, "plan");
    CHECK(!plan("duplicate"));
    request.messages.last().content = R"({"steps":[{"text":"One","done":true}]})";
    dispatch.admit("forged-completion", request, {}, {}, {}, "plan");
    CHECK(!plan("forged-completion"));
    request.messages.last().content = R"({"steps":[{"text":"Read it"}]})";
    request.materials.append({"file", "private", true});
    dispatch.admit("attachment", request, {}, {}, {}, "plan");
    CHECK(!plan("attachment"));
    request.materials.clear();
    request.messages.prepend({"tool", "prior tool text", "call"});
    dispatch.admit("tool-history", request, {}, {}, {}, "plan");
    CHECK(!plan("tool-history"));
}

static void contextMeasurements()
{
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "measured", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"user", "approved summary"}, {"user", "oldest question"}, {"assistant", "oldest answer"},
                         {"user", "latest question"}, {"assistant", "latest answer"}, {"user", "current question"}};
    std::atomic<int> measured{0}, generated{0}, promptTokens{63};
    std::atomic<bool> hold{false};
    const auto contents = [](const ModelRequest& request) {
        QStringList all;
        for (const auto& m : request.messages) all.append(m.content);
        return all;
    };
    const auto expected = QStringList{"approved summary", "latest question", "latest answer", "current question"};
    ModelDispatch dispatch([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        ++generated;
        if (request.config.provider == ModelProvider::Vllm) {
            CHECK(contents(request) == expected && request.config.model == "measured");
            CHECK(request.tools.size() == 1);
        }
        return ModelResult{ModelStatus::Completed, {}, "answered", {}};
    }, [&](const ModelRequest& request, const Cancelled& cancelled) -> std::optional<ModelTokenBudget> {
        ++measured;
        CHECK(contents(request) == expected && request.approvedEndpoint == baseline.approvedEndpoint && request.tools.size() == 1);
        while (hold && !cancelled()) QThread::msleep(1);
        if (cancelled() || !promptTokens) return {};
        return ModelTokenBudget{promptTokens, 64};
    }, nullptr);

    auto measuredResult = std::make_shared<AgentContextMeasurement>();
    auto answer = std::make_shared<ModelReply>();
    ModelStep step{"active", {}, {{"sample", "generation", {{"name", "sample"}}}}};
    dispatch.admit("direct", baseline, {}, {}, {});
    CHECK(!dispatch.measure({"direct"}, 0, measuredResult).tryResult()->hasValue() && measured == 0);
    dispatch.admit(step.runId, baseline, {}, {}, {}, {}, {}, {}, {}, true);
    const auto finishMeasure = [&] {
        auto task = dispatch.measure(step, 1, measuredResult);
        wait([&] { return task.isReady(); });
        return task.tryResult()->hasValue();
    };
    CHECK(!dispatch.measure(step, 2, measuredResult).tryResult()->hasValue() && measured == 0);
    CHECK(finishMeasure() && measuredResult->supported && measuredResult->promptTokens == 63 && measuredResult->contextLimit == 64);
    CHECK(measuredResult->availableOmissions == 1 && !measuredResult->preparedCall.isEmpty() && generated == 0);
    const auto previous = measuredResult->preparedCall;
    CHECK(finishMeasure() && measuredResult->preparedCall != previous);
    CHECK(!dispatch.generateMeasured(step.runId, previous, {}, {}, answer).tryResult()->hasValue());
    CHECK(!dispatch.generateMeasured("other", measuredResult->preparedCall, {}, {}, answer).tryResult()->hasValue());
    auto successful = dispatch.generateMeasured(step.runId, measuredResult->preparedCall, {}, {}, answer);
    wait([&] { return successful.isReady(); });
    CHECK(successful.tryResult()->hasValue() && answer->text == "answered" && generated == 1);
    CHECK(!dispatch.generateMeasured(step.runId, measuredResult->preparedCall, {}, {}, answer).tryResult()->hasValue());
    CHECK(dispatch.usage(step.runId).completedCalls == 1 && measured == 2);

    step.runId = "at-limit";
    dispatch.admit(step.runId, baseline, {}, {}, {}, {}, {}, {}, {}, true);
    promptTokens = 64;
    CHECK(finishMeasure() && measuredResult->supported && measuredResult->promptTokens == 64 && measuredResult->preparedCall.isEmpty());
    CHECK(!dispatch.generate(step, {}, answer).tryResult()->hasValue() && generated == 1);
    promptTokens = 0;
    CHECK(!finishMeasure() && measuredResult->preparedCall.isEmpty());

    step.runId = "in-flight";
    dispatch.admit(step.runId, baseline, {}, {}, {}, {}, {}, {}, {}, true);
    const int started = measured;
    hold = true;
    auto cancelled = dispatch.measure(step, 1, measuredResult);
    wait([&] { return measured > started; });
    dispatch.invalidateContextMeasurements();
    hold = false;
    wait([&] { return cancelled.isReady(); });
    CHECK(cancelled.tryResult()->error().code == pr::ErrorCode::OperationCancelled && measuredResult->preparedCall.isEmpty());
    CHECK(dispatch.measure(step, 1, measuredResult).tryResult()->error().code == pr::ErrorCode::OperationCancelled);
    CHECK(!dispatch.generate(step, {}, answer).tryResult()->hasValue());

    step.runId = "fresh-generation";
    dispatch.admit(step.runId, baseline, {}, {}, {}, {}, {}, {}, {}, true);
    promptTokens = 42;
    CHECK(finishMeasure() && !measuredResult->preparedCall.isEmpty());
    dispatch.invalidateContextMeasurements();
    CHECK(!dispatch.generateMeasured(step.runId, measuredResult->preparedCall, {}, {}, answer).tryResult()->hasValue());

    step.runId = "cancelled-step";
    pr::CancellationSource stepStop;
    step.cancel = stepStop.token();
    dispatch.admit(step.runId, baseline, {}, {}, {}, {}, {}, {}, {}, true);
    CHECK(finishMeasure() && !measuredResult->preparedCall.isEmpty());
    stepStop.requestCancel();
    CHECK(dispatch.generateMeasured(step.runId, measuredResult->preparedCall, {}, {}, answer).tryResult()->error().code ==
          pr::ErrorCode::OperationCancelled);
    CHECK(!dispatch.generateMeasured(step.runId, measuredResult->preparedCall, {}, {}, answer).tryResult()->hasValue());

    const int lastMeasured = measured;
    baseline.config.provider = ModelProvider::Replay;
    dispatch.admit("replay", baseline, {}, {}, {}, {}, {}, {}, {}, true);
    CHECK(dispatch.measure({"replay"}, 0, measuredResult).tryResult()->hasValue() && !measuredResult->supported && measured == lastMeasured);
    auto replay = dispatch.generate({"replay"}, {}, answer);
    wait([&] { return replay.isReady(); });
    CHECK(replay.tryResult()->hasValue() && generated == 2);
}

static void contextWorkspaceScope()
{
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "measured", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"user", "find files"}};
    const auto tool = workspaceQueryToolDescription(WorkspaceQueryKind::Glob, "scope-generation");
    std::atomic<int> generated{0};
    bool scopeCurrent = true;
    const auto assertRequest = [&](const ModelRequest& request) {
        CHECK(request.messages.size() == 2 && request.messages.front().content.contains("path glob"));
        CHECK(request.messages.back().content == "find files" && request.tools.size() == 1);
        CHECK(request.tools.first().toObject().value("function").toObject() == tool.function);
    };
    ModelDispatch dispatch([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        assertRequest(request);
        ++generated;
        return ModelResult{ModelStatus::Completed, {}, "no query needed", {}};
    }, [&](const ModelRequest& request, const Cancelled&) -> std::optional<ModelTokenBudget> {
        assertRequest(request);
        return ModelTokenBudget{23, 128};
    }, nullptr);
    CHECK(dispatch.admitWorkspaceSearch("search", baseline, {"workspace", {"D:/test", "root-identity"}, {}}, {},
                                       [&] { return scopeCurrent; }, [] { return true; }));
    auto budget = std::make_shared<AgentContextMeasurement>();
    const ModelStep step{"search", {}, {tool}};
    auto measure = [&] {
        auto pending = dispatch.measure(step, 0, budget);
        wait([&] { return pending.isReady(); });
        CHECK(pending.tryResult()->hasValue() && !budget->preparedCall.isEmpty());
    };
    measure();
    scopeCurrent = false;
    auto answer = std::make_shared<ModelReply>();
    CHECK(dispatch.generateMeasured("search", budget->preparedCall, {}, {}, answer).tryResult()->error().code ==
          pr::ErrorCode::OperationCancelled && generated == 0);
    scopeCurrent = true;
    measure(); // Measuring and discarding the first result must leave the search stage offered.
    auto pending = dispatch.generateMeasured("search", budget->preparedCall, {}, {}, answer);
    wait([&] { return pending.isReady(); });
    CHECK(pending.tryResult()->hasValue() && generated == 1);
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { materials(false); materials(true); materials(true, true); concurrent(); sourceBoundaries(); plans(); contextMeasurements(); contextWorkspaceScope(); }
    catch (const std::exception& ex) { qCritical() << ex.what(); return 1; }
    return 0;
}
