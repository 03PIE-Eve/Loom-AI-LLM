#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
namespace pr = plugin_runtime;
using namespace loom_ai;
using namespace loom_ai::ports;

constexpr unsigned reviewer = 1, summarizer = 2, bothRoles = reviewer | summarizer;
const QString input = QStringLiteral("The Friday archive opens at ten. Mia checks the labels.");
const QString instructions = QStringLiteral("Give the key facts in a short summary.");
const QString summary = QStringLiteral("Friday at ten. Mia checks the labels.");
const QString lateTransport = QStringLiteral("LATE-TRANSPORT-MUST-NOT-BE-SAVED");
const QString lateAgent = QStringLiteral("LATE-AGENT-MUST-NOT-BE-SAVED");

void check(bool passed, const char* reason)
{
    if (!passed) throw std::runtime_error(reason);
}

template<class Ready> bool poll(Ready ready)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    return ready();
}

template<class Ready> void wait(Ready ready, const char* reason)
{
    check(poll(ready), reason);
}

template<class T> T* widget(QWidget& page, const char* name)
{
    auto* item = page.findChild<T*>(name);
    check(item, name);
    return item;
}

class Transport {
public:
    ModelResult run(const ModelRequest& request, const Cancelled& cancelled)
    {
        ++calls;
        check(request.config.provider == ModelProvider::Replay && request.config.endpoint == QUrl("local:replay") &&
              request.messages.size() == 2 && request.messages.first().role == "system" &&
              request.messages.last().role == "user" && request.messages.last().content == input &&
              request.materials.isEmpty() && request.tools.isEmpty(), "unexpected team model scope");
        const QString& system = request.messages.first().content;
        const auto role = system.contains(instructions) ? summarizer : reviewer;
        check(role == summarizer || system.startsWith("Review only the text"), "unexpected review system instruction");
        check(!(entered.fetch_or(role) & role), "model role dispatched twice");
        while (!(released.load() & role)) {
            if (cancelled()) stopped.fetch_or(role);
            QThread::msleep(1);
        }
        if (cancelled()) stopped.fetch_or(role);
        if (role == summarizer && !cancelled())
            return {ModelStatus::Completed, {}, summary, {}, TokenCounts{9, 2, 11}};
        // Exercise the consumer with a reply and usage from a transport that ignored its stop token.
        return {ModelStatus::Completed, {}, lateTransport, {}, TokenCounts{100, 200, 300}};
    }

    std::atomic_int calls{0};
    std::atomic_uint entered{0}, stopped{0}, released{0};
};

class Agent final : public TeamTextPort {
public:
    struct Call {
        std::shared_ptr<TeamTextModelReply> reply;
        Task task;
    };

    explicit Agent(pr::ServiceRef<TeamTextModelPort> model) : model_(std::move(model)) {}

    std::optional<TeamTextDefinition> definition() const override
    {
        return TeamTextDefinition{QLatin1String(teamTextDefinitionId), QStringLiteral("审阅并生成摘要"),
            skillPresetId("loom.summary", "1.0.0", QString(64, QLatin1Char('a')), instructions)};
    }

    Task start(TeamTextIdentity id, pr::CancellationToken token, std::shared_ptr<TeamTextResult> output) override
    {
        identity = std::move(id);
        stop = std::move(token);
        output_ = std::move(output);
        return done_.task();
    }

    Call launch(TeamTextRole role)
    {
        const auto request = TeamTextModelRequest{child(role), role == TeamTextRole::Reviewer ? QString{} : instructions};
        auto reply = std::make_shared<TeamTextModelReply>();
        auto task = model_.invoke([request, reply](TeamTextModelPort& port) { return port.generate(request, {}, reply); });
        return {std::move(reply), std::move(task)};
    }

    void finishWithLateReview()
    {
        *output_ = {identity, {{child(TeamTextRole::Reviewer), TeamTextRoleStatus::Completed, TeamTextRoleError::None, lateAgent},
                             {child(TeamTextRole::Summarizer), TeamTextRoleStatus::Completed, TeamTextRoleError::None, summary}}};
        check(validTeamTextResult(identity, *output_), "test Agent outcome must be structurally valid");
        done_.resolve();
    }

    void fail(pr::ErrorCode code)
    {
        done_.reject(pr::makeError(code, "test Agent completed without returning roles"));
    }

    TeamTextIdentity identity;
    pr::CancellationToken stop;

private:
    TeamTextChild child(TeamTextRole role) const { return {identity, role, teamTextChildId(identity, role)}; }

    pr::ServiceRef<TeamTextModelPort> model_;
    std::shared_ptr<TeamTextResult> output_;
    pr::Promise<void> done_;
};

enum class Scenario { Partial, NoResult, Shutdown };

TeamTextIdentity exercise(const QString& directory, Scenario scenario)
{
    Transport transport;
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled& stopped, const TextDelta&) {
        return transport.run(request, stopped);
    }, nullptr);
    auto session = std::make_shared<SessionController>(directory, model);
    pr::Kernel kernel(std::make_shared<pr::qt::QtScheduler>());
    auto services = kernel.services();
    auto gateway = std::shared_ptr<TeamTextModelPort>(session, &session->teamText());
    auto gatewayStage = services.stage<TeamTextModelPort>({teamTextModelKey}, gateway).value();
    check(gatewayStage.publish().hasValue(), "publish actual team model gateway");
    auto agent = std::make_shared<Agent>(services.find<TeamTextModelPort>({teamTextModelKey}).value());
    auto agentStage = services.stage<TeamTextPort>({teamTextKey}, agent).value();
    check(agentStage.publish().hasValue(), "publish controllable team Agent");

    try {
        auto page = session->createPage();
        page->resize(950, 620);
        page->show();
        session->bindTo({});
        session->teamText().attach(services.find<TeamTextPort>({teamTextKey}).value(), {});
        auto* mode = widget<QComboBox>(*page, "loomAiMode");
        auto* presets = widget<QComboBox>(*page, "loomAiAgentPreset");
        wait([&] { return mode->isEnabled() && presets->findData("team-text") >= 0; }, "team preset unavailable");
        mode->setCurrentIndex(1);
        const int preset = presets->findData("team-text");
        presets->setCurrentIndex(preset);
        check(QMetaObject::invokeMethod(presets, "activated", Q_ARG(int, preset)), "activate team preset");
        widget<QPlainTextEdit>(*page, "loomAiPrompt")->setPlainText(input);
        auto* send = widget<QPushButton>(*page, "loomAiSend");
        auto* stop = widget<QPushButton>(*page, "loomAiStop");
        wait([&] { return send->isEnabled(); }, "team send unavailable");
        send->click();
        wait([&] { return validTeamTextIdentity(agent->identity); }, "Agent did not receive the admitted Run");
        const auto conversation = agent->identity.owner.conversationId;

        const auto beginUserStop = [&] {
            wait([&] { return stop->isVisible() && stop->isEnabled(); }, "team Stop unavailable");
            stop->click();
            wait([&] { return agent->stop.isCancellationRequested(); }, "user Stop did not reach the Agent");
            check(session->teamText().busyFor(conversation) && session->teamText().cancelling(conversation),
                  "user Stop ended the parent before Agent settled");
        };

        if (scenario == Scenario::NoResult) {
            beginUserStop();
            agent->fail(pr::ErrorCode::OperationCancelled);
        } else {
            const auto reviewing = agent->launch(TeamTextRole::Reviewer);
            const auto summarizing = agent->launch(TeamTextRole::Summarizer);
            wait([&] { return transport.entered == bothRoles; }, "both actual model calls were not in flight");
            if (scenario == Scenario::Partial) {
                transport.released = summarizer;
                wait([&] { return summarizing.task.isReady(); }, "summary did not commit before Stop");
                check(summarizing.task.tryResult()->hasValue() && summarizing.reply->text == summary &&
                      !reviewing.task.isReady(), "summary failed or review was released early");
                beginUserStop();
                wait([&] { return transport.stopped == reviewer; }, "review transport missed user Stop");
                const auto late = agent->launch(TeamTextRole::Reviewer);
                wait([&] { return late.task.isReady(); }, "late role request did not settle");
                check(!late.task.tryResult()->hasValue() && late.reply->text.isEmpty() && transport.calls == 2,
                      "late role request reached the model or supplied a reply");
                transport.released = bothRoles;
                wait([&] { return reviewing.task.isReady(); }, "stopped review did not drain");
                check(!reviewing.task.tryResult()->hasValue() && reviewing.reply->text.isEmpty() &&
                      session->teamText().busyFor(conversation), "late model result escaped or parent did not wait for Agent");
                agent->finishWithLateReview();
            } else {
                const auto closing = session->stop();
                wait([&] { return agent->stop.isCancellationRequested() && transport.stopped == bothRoles; },
                     "session shutdown did not stop the Agent and both model calls");
                transport.released = reviewer;
                wait([&] { return reviewing.task.isReady(); }, "review did not drain during shutdown");
                check(!closing.isReady() && !summarizing.task.isReady() &&
                      !reviewing.task.tryResult()->hasValue() && reviewing.reply->text.isEmpty(),
                      "shutdown completed before both lanes drained or accepted late review");
                transport.released = bothRoles;
                wait([&] { return summarizing.task.isReady(); }, "summary did not drain during shutdown");
                check(!closing.isReady() && !summarizing.task.tryResult()->hasValue() && summarizing.reply->text.isEmpty(),
                      "shutdown completed before the Agent settled or accepted late summary");
                agent->fail(pr::ErrorCode::ServiceRetiring);
            }
        }
        wait([&] { return !session->teamText().busyFor(conversation); }, "team parent did not settle");
        const auto closing = session->stop();
        wait([&] { return closing.isReady(); }, "session did not close history");
        check(closing.tryResult()->hasValue(), "session shutdown failed");
        check(transport.calls == (scenario == Scenario::NoResult ? 0 : 2), "unexpected model call count");
        const auto closed = kernel.close();
        wait([&] { return closed.isReady(); }, "runtime did not retire optional test services");
        check(closed.tryResult()->hasValue(), "runtime retirement failed");
        return agent->identity;
    } catch (...) {
        transport.released = bothRoles;
        agent->fail(pr::ErrorCode::ServiceRetiring);
        const auto closing = session->stop();
        poll([&] { return closing.isReady(); });
        const auto closed = kernel.close();
        poll([&] { return closed.isReady(); });
        throw;
    }
}

void verify(Scenario scenario, const QString& expectedStatus, const QString& expectedText)
{
    QTemporaryDir directory;
    check(directory.isValid(), "team history directory");
    {
        QSettings settings(directory.filePath("models.ini"), QSettings::IniFormat);
        settings.setValue("provider", "replay");
        settings.setValue("model", "native-test");
    }
    const auto id = exercise(directory.path(), scenario).owner;
    HistoryStore database(directory.path());
    const auto turns = database.turns(id.conversationId);
    check(turns.size() == 1 && turns[0].taskId == id.taskId && turns[0].runId == id.runId &&
          turns[0].presetId == "team-text" && turns[0].status == expectedStatus &&
          turns[0].prompt == input && turns[0].text == expectedText, "wrong durable original Run or report");
    qint64 cancelling = 0, terminal = 0;
    for (const auto& event : database.eventsAfter(id.conversationId, 0)) {
        if (event.runId != id.runId || event.taskId != id.taskId) continue;
        check(!event.text.contains(lateTransport) && !event.text.contains(lateAgent), "late reply reached durable events");
        if (event.kind == "cancelling") {
            check(cancelling == 0, "multiple durable stopping transitions");
            cancelling = event.seq;
        }
        if (event.kind == expectedStatus) {
            check(terminal == 0, "multiple durable terminal transitions");
            terminal = event.seq;
        }
    }
    check(cancelling > 0 && terminal > cancelling, "durable stopping event missing ahead of the terminal outcome");
    const auto usage = database.statistics(id.conversationId).usage;
    const bool partial = scenario == Scenario::Partial;
    check(usage.completedCalls == (partial ? 1 : 0) && usage.reportedCalls == (partial ? 1 : 0) &&
          usage.inputTokens == (partial ? 9 : 0) && usage.outputTokens == (partial ? 2 : 0) &&
          usage.totalTokens == (partial ? 11 : 0), "late usage escaped or earlier accepted usage did not persist");
}
} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try {
        verify(Scenario::Partial, "completed", QStringLiteral("## 审阅\n\n已取消。\n\n## 摘要\n\n") + summary);
        verify(Scenario::NoResult, "cancelled", QStringLiteral("## 审阅\n\n已取消。\n\n## 摘要\n\n已取消。"));
        verify(Scenario::Shutdown, "interrupted", QStringLiteral("## 审阅\n\n已中断。\n\n## 摘要\n\n已中断。"));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
