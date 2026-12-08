#include "model_dispatch.hpp"
#include "transcript.hpp"
#include <plugin_runtime/kernel.hpp>
#include <plugin_runtime/qt/scheduler.hpp>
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

void check(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
template<typename P> void wait(P predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < 90000) { QCoreApplication::processEvents(); QThread::msleep(1); }
    check(predicate(), "delegated review timeout");
}
bool completed(const Task& task)
{
    wait([&] { return task.isReady(); });
    return task.tryResult()->hasValue();
}
void test(bool live)
{
    const auto text = QStringLiteral("The synthetic shipment arrived two hours late. Please review this statement.");
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"),
        QUrl(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()))};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"system", "UNRELATED-INSTRUCTION"}, {"user", "UNRELATED-QUESTION"},
                         {"assistant", "UNRELATED-ANSWER"}, {"user", text}};
    baseline.materials = {{"private.txt", "UNRELATED-MATERIAL", true}};
    baseline.materialIds = QStringList{"M"};
    baseline.tools.append(QJsonObject{{"type", "function"}});
    baseline.output = ModelOutput::Plan;
    enum class Reply { Valid, Wait, Failed, Empty, Tool };
    std::atomic<Reply> mode{Reply::Valid};
    std::atomic_int invoked{0};
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled& stop, const TextDelta& delta) {
        ++invoked;
        check(request.config.endpoint == baseline.config.endpoint && request.approvedEndpoint == request.config.endpoint &&
              request.config.model == baseline.config.model && request.config.provider == ModelProvider::Vllm, "wrong destination");
        check(request.output == ModelOutput::Text && request.messages.size() == 2 && request.messages.front().role == "system" &&
              request.messages.front().content.startsWith("Review only the text") && request.messages.last().role == "user" &&
              request.messages.last().content == text && request.tools.isEmpty() && request.materials.isEmpty() &&
              request.materialIds.isEmpty(), "child received private parent context or inherited tools");
        if (live) return runModel(request, stop, delta);
        switch (mode.load()) {
        case Reply::Valid: delta("report"); return ModelResult{ModelStatus::Completed, {}, "report", {}, TokenCounts{9, 1, 10}};
        case Reply::Wait:
            while (!stop()) QThread::msleep(1);
            return ModelResult{ModelStatus::Cancelled, {}, {}, {}};
        case Reply::Failed: return ModelResult{ModelStatus::Failed, "offline", {}, {}};
        case Reply::Empty: return ModelResult{ModelStatus::Completed, {}, "  ", {}};
        case Reply::Tool: return ModelResult{ModelStatus::Completed, {}, "report", QJsonArray{QJsonObject{{"id", "operation"}}}};
        }
        throw std::runtime_error("unknown test mode");
    }, nullptr);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    const auto binding = kernel.services().stage<DelegatedReviewPort>({delegatedReviewKey}, model).value();
    check(binding.publish().hasValue(), "publish delegated service");
    const auto ref = kernel.services().find<DelegatedReviewPort>({delegatedReviewKey}).value();
    auto output = std::make_shared<AgentReply>();
    QString streamed;
    auto review = [&](const QString& id, const QString& child, pr::CancellationToken stop = {}) {
        return ref.invoke([&](auto& port) {
            return port.review(id, child, stop, [&](const QString& delta) { streamed += delta; }, output);
        });
    };
    auto admit = [&](const QString& id) { model->admit(id, baseline, {{"M", "private.txt", "bytes", {}}}, {"M"}, {}, "delegated-review"); };
    admit("a");
    admit("b");
    check(!completed(review("missing", delegatedReviewChildId("missing"))) &&
          !completed(review("a", delegatedReviewChildId("b"))), "unknown run or foreign child admitted");
    model->admit("ordinary", baseline, {}, {}, {}, "analysis");
    check(!completed(review("ordinary", delegatedReviewChildId("ordinary"))), "ordinary run delegated");
    check(!completed(model->generate({"a"}, {}, std::make_shared<ModelReply>())) &&
          !completed(model->plan("a", {}, std::make_shared<PlanReply>())), "delegate escaped into generic model API");
    auto otherEndpoint = baseline;
    otherEndpoint.approvedEndpoint.setPort(baseline.config.endpoint.port() == 8001 ? 8002 : 8001);
    model->admit("wrong-endpoint", otherEndpoint, {}, {}, {}, "delegated-review");
    check(!completed(review("wrong-endpoint", delegatedReviewChildId("wrong-endpoint"))), "unapproved endpoint allowed");
    auto otherRole = baseline;
    otherRole.messages.last().role = "assistant";
    model->admit("other-role", otherRole, {}, {}, {}, "delegated-review");
    check(!completed(review("other-role", delegatedReviewChildId("other-role"))), "not the current user message");
    check(invoked == 0, "out-of-scope request reached runner");
    check(completed(review("a", delegatedReviewChildId("a"))), "valid review rejected");
    check(!streamed.trimmed().isEmpty() && streamed == output->text && output->references.isEmpty(), "invalid review output");
    check(model->usage("a").completedCalls == 1 && !completed(review("a", delegatedReviewChildId("a"))) && invoked == 1,
          "duplicate model operation or lost parent usage");
    if (!live) {
        for (const auto response : {Reply::Failed, Reply::Empty, Reply::Tool}) {
            const auto id = QString::number(static_cast<int>(response));
            mode = response;
            admit(id);
            const int before = invoked.load();
            *output = {};
            check(!completed(review(id, delegatedReviewChildId(id))) && !completed(review(id, delegatedReviewChildId(id))) &&
                  invoked == before + 1 && output->text.isEmpty() && output->references.isEmpty(), "failed child retried or produced a report");
        }
        mode = Reply::Wait;
        for (int index = 0; index < 2; ++index) {
            const auto id = "pending-" + QString::number(index);
            admit(id);
            pr::CancellationSource child;
            const int before = invoked.load();
            auto running = review(id, delegatedReviewChildId(id), child.token());
            wait([&] { return invoked > before; });
            check(!completed(review(id, delegatedReviewChildId(id))), "concurrent review accepted");
            if (index == 0) child.requestCancel(); else model->release(id);
            check(!completed(running) && !completed(review(id, delegatedReviewChildId(id))) && invoked == before + 1,
                  "retired child dispatched or could replay");
        }
    }
    HistoryTurn turn;
    turn.runId = "a";
    turn.status = "completed";
    turn.presetId = "delegated-review";
    const auto child = delegatedReviewChildId("a");
    const auto timeline = projectTranscript({turn}, {{0, "t", "a", "delegation_started", child, "delegation.started"},
                                                    {0, "t", "a", "delegation_completed", child, "delegation.completed"}});
    check(timeline.size() == 4 && timeline[1].text == QStringLiteral("委派审阅已开始") &&
          timeline[2].text == QStringLiteral("委派审阅已完成") && timeline[1].detail == child && timeline[2].detail == child,
          "parent timeline lost stable child identity");
    check(completed(model->shutdown()), "model owner did not drain");
    auto close = kernel.close();
    wait([&] { return close.isReady(); });
    check(close.tryResult()->hasValue() && close.tryResult()->value().quiescent, "service kernel did not drain");
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { test(app.arguments().contains("live")); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
