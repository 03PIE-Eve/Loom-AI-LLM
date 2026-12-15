#include "../installed_host.hpp"
#include <loom_ai/agent_context.hpp>
#include <loom_ai/material_source.hpp>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QTimer>
#include <iostream>

namespace {
using namespace loom_ai::ports;
namespace pr = plugin_runtime;

// Publish only this test Agent. The Session, Gateway and material reader are installed packages.
const auto question = QStringLiteral("A04_CONTEXT_MEASURED_817");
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
                      pr::ServiceRef<MaterialToolPort> materials, pr::ServiceRef<HarnessPort> harness)
        : model_(std::move(model)), context_(std::move(context)), source_(std::move(source)),
          materials_(std::move(materials)), harness_(std::move(harness)) {}

    Task start(RunInput input, Delta delta, Update update, std::shared_ptr<AgentReply> reply) override
    {
        if (active_ || !reply || input.prompt != question)
            return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Unexpected Agent context fixture turn"));
        const auto run = std::make_shared<Run>(Run{std::move(input), std::move(delta), std::move(update), std::move(reply)});
        active_ = run;
        post(run, &ContextProbeAgent::requestRead);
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

    void requestRead(Run& run)
    {
        verify(run.input.snapshots.size() == 1 && run.input.materialIds.size() == 1 &&
               run.input.snapshots.first().bytes.isEmpty() && run.input.snapshots.first().id == run.input.materialIds.first(),
               "the admitted Agent did not receive exactly the selected material metadata");
        const auto& metadata = run.input.snapshots.first();
        checked(harness_.withService([&](auto& port) {
            const auto tools = port.tools();
            verify(tools.size() == 1 && tools.first().name == "read_material", "expected the bound material reader");
            run.description = tools.first();
        }));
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
        settled(materials_.invoke([&](auto& port) { return port.read(snapshot, run.input.cancel, result); }));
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
    pr::ServiceRef<MaterialToolPort> materials_;
    pr::ServiceRef<HarnessPort> harness_;
    std::shared_ptr<Run> active_;
};

}

void InstalledHost::publishContextProbeAgent()
{
    const auto services = kernel_->services();
    const auto probe = std::make_shared<ContextProbeAgent>(checked(services.find<ModelPort>({modelKey})),
        checked(services.find<AgentContextPort>({agentContextKey})), checked(services.find<MaterialSourcePort>({materialSourceKey})),
        checked(services.find<MaterialToolPort>({materialsKey})), checked(services.find<HarnessPort>({harnessKey})));
    const auto extension = checked(kernel_->registerPlugin("test.installed.agent.context-probe", [probe](pr::Context context) {
        checked(context.provide<AgentPort>({agentKey}, probe));
        return pr::completedTask();
    }, {}, {pr::ServiceOutput::of<AgentPort>({agentKey})}));
    settled(checked(kernel_->mount(extension)).ready());
}
