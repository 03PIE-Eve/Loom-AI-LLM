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
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { test(app.arguments().contains("live")); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
