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
void check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
template<class T> bool succeeded(const pr::Task<T>& task)
{
    QElapsedTimer timer;
    timer.start();
    while (!task.isReady() && timer.elapsed() < 90000) { QCoreApplication::processEvents(); QThread::msleep(1); }
    check(task.isReady(), "skill task timed out");
    return task.tryResult()->hasValue();
}

void test(bool live)
{
    const QString instructions = QStringLiteral("Give a concise summary in the user's language.\nKeep the colour name.");
    const auto token = skillPresetId("colour-summary", "1.0", QString(64, 'c'), instructions);
    const auto next = skillPresetId("colour-summary", "1.1", QString(64, 'a'), instructions);
    const QString text = QStringLiteral("Two synthetic crates are blue.");
    const QString system = QStringLiteral("Apply the selected skill instructions to the current user message. "
        "Follow the user's requested language and format.\n\n") + instructions;
    ModelRequest original;
    original.messages = {{"system", "STALE INSTRUCTIONS"}, {"user", "OLD PROMPT"}, {"assistant", "OLD ANSWER"}, {"user", text}};
    original.config = {ModelProvider::Vllm, qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"),
        QUrl(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()))};
    original.approvedEndpoint = original.config.endpoint;
    original.materialIds.append("M");
    original.materials.append({"private.txt", "UNRELATED MATERIAL", true});
    original.tools.append(QJsonObject{{"type", "function"}});
    std::atomic_int count{0};
    auto owner = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled& stop, const TextDelta& delta) {
        ++count;
        check(request.config.endpoint == original.config.endpoint && request.approvedEndpoint == original.approvedEndpoint &&
              request.config.model == original.config.model && request.config.provider == ModelProvider::Vllm, "wrong endpoint");
        check(request.messages.size() == 2 && request.messages[0].role == "system" && request.messages[0].content == system &&
              request.messages[1].role == "user" && request.messages[1].content == text && request.tools.isEmpty() &&
              request.materials.isEmpty() && request.materialIds.isEmpty() && request.output == ModelOutput::Text, "scope leak");
        if (live) return runModel(request, stop, delta);
        delta("blue"); return ModelResult{ModelStatus::Completed, {}, "blue", {}, TokenCounts{4, 1, 5}};
    }, nullptr);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    auto handle = kernel.services().stage<SkillModelPort>({skillModelKey}, owner).value();
    check(handle.publish().hasValue(), "cannot publish Skill service");
    const auto ref = kernel.services().find<SkillModelPort>({skillModelKey}).value();
    bool available = true;
    const auto catalog = [&] { return available; };
    auto output = std::make_shared<AgentReply>();
    QString streamed;
    auto run = [&](const QString& id, const QString& selected, const QString& body, pr::CancellationToken stop = {}) {
        return ref.invoke([&](auto& port) {
            return port.generateWithSkill(id, selected, body, stop, [&](const QString& delta) { streamed += delta; }, output);
        });
    };
    owner->admit("a", original, {{"M", "private.txt", "UNRELATED MATERIAL", {}}}, {"M"}, {}, token, {}, catalog);
    owner->admit("normal", original, {}, {}, {});
    check(!succeeded(run("missing", token, instructions)) && !succeeded(run("normal", token, instructions)) &&
          !succeeded(run("a", next, instructions)), "unselected token admitted");
    for (const auto& invalid : QStringList{QString{}, instructions + " altered", QString(24577, 'x'), QString(QChar::Null)})
        check(!succeeded(run("a", token, invalid)), "wrong instructions accepted");
    check(!succeeded(owner->generate({"a"}, {}, std::make_shared<ModelReply>())) &&
          !succeeded(owner->plan("a", {}, std::make_shared<PlanReply>())) &&
          !succeeded(owner->review("a", delegatedReviewChildId("a"), {}, {}, output)), "skill escaped scoped port");
    owner->admit("malformed", original, {}, {}, {}, "skill:bad");
    check(!succeeded(owner->generate({"malformed"}, {}, std::make_shared<ModelReply>())), "malformed skill escaped");
    auto unapproved = original;
    unapproved.approvedEndpoint = QUrl("http://127.0.0.1:1/v1/chat/completions");
    owner->admit("wrong-endpoint", unapproved, {}, {}, {}, token, {}, catalog);
    check(!succeeded(run("wrong-endpoint", token, instructions)), "wrong endpoint admitted");

    owner->admit("revoked", original, {}, {}, {}, token, {}, catalog);
    available = false;
    check(!succeeded(run("revoked", token, instructions)), "withdrawn skill used");
    available = true;
    check(!succeeded(run("revoked", token, instructions)), "reinstalled skill revived withdrawn run");
    pr::CancellationSource cancelled;
    cancelled.requestCancel();
    check(!succeeded(run("a", token, instructions, cancelled.token())) && count == 0, "cancel reached model");
    check(succeeded(run("a", token, instructions)), "authorized skill failed");
    check(count == 1 && !streamed.trimmed().isEmpty() && output->text == streamed && output->references.isEmpty() &&
          owner->usage("a").completedCalls == 1 && !succeeded(run("a", token, instructions)), "bad reply, usage or duplicate call");

    HistoryTurn turn;
    turn.runId = "a";
    turn.presetId = token;
    turn.status = "completed";
    const auto timeline = projectTranscript({turn}, {{0, "t", "a", "skill_activated", token, "skill.activated"}});
    check(timeline.size() == 3 && timeline[1].text == QStringLiteral("已激活技能") && timeline[1].detail == token, "lost exact historical version");
    check(succeeded(owner->shutdown()) && succeeded(kernel.close()), "failed retirement");
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { test(app.arguments().contains("live")); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
