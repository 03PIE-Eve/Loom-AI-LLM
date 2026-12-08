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

static void materials(bool allow)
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
    // An in-memory provider records exactly what the remote transport would see.
    ModelDispatch dispatch([&](const ModelRequest& req, const Cancelled&, const TextDelta& delta) -> ModelResult {
        ++invoked;
        if (req.messages.last().role == "user") return {ModelStatus::Completed, {}, {}, {call}, TokenCounts{10, 4, 14}};
        if (req.messages.last().content != "snapshot body") return {ModelStatus::Failed, "Wrong material"};
        delta("report");
        return {ModelStatus::Completed, {}, "report", {}};
    }, nullptr);
    dispatch.admit("run", baseline, {mat}, allow ? QSet<QString>{"M"} : QSet<QString>{}, {});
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
    task = dispatch.generate(step, [&](const QString& part) {
        owner = QThread::currentThread() == dispatch.thread() && part == "report";
    }, output);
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

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { materials(false); materials(true); concurrent(); sourceBoundaries(); plans(); }
    catch (const std::exception& ex) { qCritical() << ex.what(); return 1; }
    return 0;
}
