#include "installed_agent_context.hpp"
#include "installed_chat.hpp"

#include <loom_ai/agent_context.hpp>
#include <loom_ai/material_source.hpp>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFrame>
#include <QJsonDocument>
#include <QPushButton>
#include <QTimer>
#include <iostream>
#include <optional>

namespace {
using namespace loom_ai::ports;
namespace pr = plugin_runtime;

const auto oldQuestion = QStringLiteral("A04_CONTEXT_OLD_817");
const auto latestQuestion = QStringLiteral("A04_CONTEXT_LATEST_817");
const auto question = QStringLiteral("A04_CONTEXT_MEASURED_817");
const auto fallbackQuestion = QStringLiteral("A04_CONTEXT_FALLBACK_817");
const auto generatedAnswer = QStringLiteral("A04_CONTEXT_GENERATED_817");
const auto evidence = QStringLiteral("A04_APPROVED_SNAPSHOT_817\n");
const auto action = QStringLiteral("a04.approved-read");
constexpr int contextLimit = 512;
constexpr int trimmedTokens = 173;

bool succeeded(const Task& task)
{
    until([&] { return task.isReady(); }, "the installed context service did not settle");
    return task.tryResult()->hasValue();
}

class ContextProbeAgent final : public AgentPort, public std::enable_shared_from_this<ContextProbeAgent> {
public:
    ContextProbeAgent(pr::ServiceRef<ModelPort> model, pr::ServiceRef<AgentContextPort> context,
                      pr::ServiceRef<MaterialSourcePort> source,
                      std::optional<pr::ServiceRef<MaterialToolPort>> materials)
        : model_(std::move(model)), context_(std::move(context)), source_(std::move(source)), materials_(std::move(materials)) {}

    Task start(RunInput input, Delta delta, Update update, std::shared_ptr<AgentReply> reply) override
    {
        if (active_ || !reply || (input.prompt != question && input.prompt != fallbackQuestion))
            return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Unexpected Agent context fixture turn"));
        const auto run = std::make_shared<Run>(Run{std::move(input), std::move(delta), std::move(update), std::move(reply)});
        active_ = run;
        post(run, run->input.prompt == fallbackQuestion ? &ContextProbeAgent::fallback : &ContextProbeAgent::requestRead);
        return run->done.task();
    }

    bool answer(const QString& runId, const QString& actionId, bool allow) override
    {
        if (!active_ || active_->input.runId != runId || actionId != action || !active_->waitingForApproval)
            return false;
        const auto run = active_;
        run->waitingForApproval = false;
        if (allow) post(run, &ContextProbeAgent::measured);
        else {
            run->done.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "User denied the material read"));
            active_.reset();
        }
        return true;
    }

private:
    struct Run {
        RunInput input;
        Delta delta;
        Update update;
        std::shared_ptr<AgentReply> reply;
        pr::Promise<void> done;
        ToolDescription description;
        ModelReply issued;
        QString ticket;
        bool waitingForApproval = false;
    };

    void post(const std::shared_ptr<Run>& run, void (ContextProbeAgent::*action)(Run&))
    {
        // Let the UI regain control while the Agent waits for an approval decision.
        QTimer::singleShot(0, QCoreApplication::instance(), [self = shared_from_this(), run, action] {
            try {
                ((*self).*action)(*run);
            } catch (const std::exception& error) {
                std::cerr << "Agent context fixture: " << error.what() << '\n';
                run->done.reject(pr::makeError(pr::ErrorCode::CallbackFailed, error.what()));
                self->active_.reset();
            }
        });
    }

    AgentContextMeasurement measure(const ModelStep& step, int omit)
    {
        auto result = std::make_shared<AgentContextMeasurement>();
        settled(context_.invoke([&](auto& port) { return port.measure(step, omit, result); }));
        return *result;
    }

    void fallback(Run& run)
    {
        const ModelStep step{run.input.runId, {}, {}, {}, run.input.cancel};
        const auto result = measure(step, 0);
        verify(!result.supported && result.preparedCall.isEmpty(), "unsupported replay route issued a measured call");
        auto output = std::make_shared<ModelReply>();
        settled(model_.invoke([&](auto& port) { return port.generate(step, run.delta, output); }));
        verify(output->text.contains(fallbackQuestion) && output->toolCalls.isEmpty(), "legacy ModelPort generation failed");
        run.reply->text = output->text;
        run.done.resolve();
        active_.reset();
    }

    void requestRead(Run& run)
    {
        verify(materials_.has_value(), "the installed material reader did not publish its tool");
        verify(run.input.snapshots.size() == 1 && run.input.materialIds.size() == 1 &&
               run.input.snapshots.first().bytes.isEmpty() && run.input.snapshots.first().id == run.input.materialIds.first(),
               "the admitted Agent did not receive exactly the selected material metadata");
        const auto& metadata = run.input.snapshots.first();
        checked(materials_->withService([&](auto& port) { run.description = port.describe(); }));
        const ModelStep step{run.input.runId, {}, {run.description}, {}, run.input.cancel};
        auto issued = std::make_shared<ModelReply>();
        settled(model_.invoke([&](auto& port) { return port.generate(step, {}, issued); }));
        verify(issued->toolCalls.size() == 1, "the installed model did not issue one material call");
        const auto call = issued->toolCalls.first().toObject();
        const auto function = call.value("function").toObject();
        const auto arguments = QJsonDocument::fromJson(function.value("arguments").toString().toUtf8()).object();
        verify(function.value("name") == QStringLiteral("read_material") &&
               arguments == QJsonObject{{"materialId", metadata.id}}, "the model changed the admitted material scope");

        checked(source_.withService([&](auto& port) { run.ticket = checked(port.prepare(run.input.runId, action, metadata)); }));
        checked(source_.withService([&](auto& port) {
            verify(!port.checkout(run.input.runId, action, run.ticket).hasValue(), "attachment was readable before owner approval");
        }));
        run.issued = std::move(*issued);
        run.waitingForApproval = true;
        run.update({action, QStringLiteral("approval_requested"), {}});
    }

    void measured(Run& run)
    {
        Material snapshot;
        checked(source_.withService([&](auto& port) { snapshot = checked(port.checkout(run.input.runId, action, run.ticket)); }));
        auto result = std::make_shared<ToolReply>();
        settled(materials_->invoke([&](auto& port) { return port.read(snapshot, run.input.cancel, result); }));
        verify(result->text == evidence && result->references == run.input.materialIds,
               "the installed material tool did not return the approved snapshot");
        const auto call = run.issued.toolCalls.first().toObject();
        const QJsonArray continuation{
            QJsonObject{{"role", "assistant"}, {"content", run.issued.text}, {"tool_calls", run.issued.toolCalls}},
            QJsonObject{{"role", "tool"}, {"tool_call_id", call.value("id")}, {"content", result->text}},
        };
        const ModelStep step{run.input.runId, continuation, {run.description}, run.input.materialIds, run.input.cancel};

        auto forged = step;
        auto invented = forged.continuation.last().toObject();
        invented.insert("content", QStringLiteral("A04_FORGED_SNAPSHOT_817"));
        forged.continuation.replace(forged.continuation.size() - 1, invented);
        verify(!succeeded(context_.invoke([&](auto& port) {
            return port.measure(forged, 1, std::make_shared<AgentContextMeasurement>());
        })), "unverified material content reached measurement");

        const auto full = measure(step, 0);
        verify(full.supported && full.availableOmissions == 1 && full.promptTokens == contextLimit &&
               full.contextLimit == contextLimit && full.preparedCall.isEmpty(), "full context unexpectedly left a generation receipt");
        verify(!succeeded(model_.invoke([&](auto& port) {
            return port.generate(step, {}, std::make_shared<ModelReply>());
        })), "the ordinary model route bypassed the measured context limit");
        const auto reduced = measure(step, 1);
        verify(reduced.supported && reduced.promptTokens == trimmedTokens && reduced.contextLimit == contextLimit &&
               !reduced.preparedCall.isEmpty(), "trimmed context did not issue a valid receipt");

        auto generated = std::make_shared<ModelReply>();
        const auto generate = [&](const QString& runId, const QString& proof, Delta delta) {
            return context_.invoke([runId, proof, token = run.input.cancel, delta = std::move(delta), generated](auto& port) {
                return port.generateMeasured(runId, proof, token, delta, generated);
            });
        };
        verify(!succeeded(generate(QStringLiteral("foreign-fixture-run"), reduced.preparedCall, {})) &&
               !succeeded(generate(step.runId, reduced.preparedCall + QStringLiteral("-invalid"), {})),
               "a foreign Run or altered receipt was allowed to generate");
        settled(generate(step.runId, reduced.preparedCall, run.delta));
        verify(!succeeded(generate(step.runId, reduced.preparedCall, {})), "the measured receipt could be used twice");
        verify(generated->text == generatedAnswer && generated->toolCalls.isEmpty(), "the measured call did not return the scoped answer");
        *run.reply = {generated->text, run.input.materialIds};
        run.done.resolve();
        active_.reset();
    }

    pr::ServiceRef<ModelPort> model_;
    pr::ServiceRef<AgentContextPort> context_;
    pr::ServiceRef<MaterialSourcePort> source_;
    std::optional<pr::ServiceRef<MaterialToolPort>> materials_;
    std::shared_ptr<Run> active_;
};

void awaitAnswer(const InstalledHost& host, const QString& text)
{
    until([&] { return answersWith(host, text) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
          "the Agent context fixture reply did not settle");
}
}

void InstalledHost::publishContextProbeAgent()
{
    const auto services = kernel_->services();
    const auto materials = services.find<MaterialToolPort>({materialsKey});
    const auto probe = std::make_shared<ContextProbeAgent>(checked(services.find<ModelPort>({modelKey})),
        checked(services.find<AgentContextPort>({agentContextKey})), checked(services.find<MaterialSourcePort>({materialSourceKey})),
        materials.hasValue() ? std::optional<pr::ServiceRef<MaterialToolPort>>{materials.value()} : std::nullopt);
    const auto extension = checked(kernel_->registerPlugin("test.installed.agent.context-probe", [probe](pr::Context context) {
        checked(context.provide<AgentPort>({agentKey}, probe));
        return pr::completedTask();
    }, {}, {pr::ServiceOutput::of<AgentPort>({agentKey})}));
    settled(checked(kernel_->mount(extension)).ready());
}

void exerciseInstalledAgentContext(InstalledHost& host, const QString& material, bool fallback)
{
    if (!fallback) {
        submit(host, oldQuestion);
        awaitAnswer(host, QStringLiteral("A04_CONTEXT_OLD_ANSWER_817"));
        submit(host, latestQuestion);
        awaitAnswer(host, QStringLiteral("A04_CONTEXT_LATEST_ANSWER_817"));
    }
    host.publishContextProbeAgent();
    until([&] { return control<QComboBox>(host, "loomAiMode")->isEnabled(); }, "the installed test Agent was not offered");
    if (fallback) {
        submit(host, fallbackQuestion, true);
        awaitAnswer(host, fallbackQuestion);
        return;
    }

    chooseMaterial(host, material);
    auto* upload = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    verify(upload->isVisible() && !upload->isChecked(), "test material upload was not gated");
    upload->click();
    submit(host, question, true);
    until([&] { return control<QFrame>(host, "loomAiApproval")->isVisible(); }, "the measured Run did not request real owner approval");
    control<QPushButton>(host, "loomAiAllow")->click();
    awaitAnswer(host, generatedAnswer);
}
