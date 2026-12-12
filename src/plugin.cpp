#include "session_controller.hpp"
#include "history_location.hpp"
#include "local_data_uninstall.hpp"
#include <loom_ai/agent_context.hpp>
#include <plugin_runtime/module/qt_plugin.hpp>
#include <plugin_runtime/ui/commands.hpp>
#include <plugin_runtime/ui/output.hpp>
#include <plugin_runtime/ui/pages.hpp>
#include <QDir>
#include <QCoreApplication>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>

namespace pr = plugin_runtime;
namespace ui = plugin_runtime::ui;
using loom_ai::SessionController;
using namespace loom_ai::ports;

namespace {
pr::Task<void> status(const pr::Result<void>& result)
{
    return result.hasValue() ? pr::completedTask() : pr::failedTask(result.error());
}

template<class Port, class Connection>
pr::Result<void> mountConnection(const pr::Context& root, const std::shared_ptr<SessionController>& session,
                                const char* key, Connection& (SessionController::*member)(),
                                void (Connection::*detach)() = &Connection::detach)
{
    pr::Runtime child([session, key, member, detach](pr::Context context) {
        auto route = context.consume<Port>({key});
        if (!route.hasValue()) return pr::failedTask(route.error());
        auto effect = context.effect([session, member, detach, ref = route.value()](pr::EffectSetupContext setup) {
            auto cleanup = setup.addCleanup([session, member, detach] {
                (((*session).*member)().*detach)();
                return pr::completedTask();
            });
            if (!cleanup.hasValue()) return pr::failedTask(cleanup.error());
            ((*session).*member)().attach(ref, setup.cancellation());
            return pr::completedTask();
        }, std::string(key) + ".connection");
        return effect.hasValue() ? effect.value().ready() : pr::failedTask(effect.error());
    }, {pr::ServiceRequirement::of<Port>({key})});
    const auto mounted = root.inject(child);
    return mounted.hasValue() ? pr::Result<void>::success() : pr::Result<void>::failure(mounted.error());
}

void mountDiagnosticOutput(const pr::Context& owner, const std::shared_ptr<SessionController>& session)
{
    pr::Runtime child([owner, session](pr::Context context) {
        auto output = context.consume<ui::OutputService>({"ui.output"});
        if (!output.hasValue()) return pr::failedTask(output.error());
        auto effect = context.effect([owner, session, output = output.value()](pr::EffectSetupContext setup) {
            auto cleanup = setup.addCleanup([session] {
                session->setDiagnosticOutput({});
                return pr::completedTask();
            });
            if (!cleanup.hasValue()) return pr::failedTask(cleanup.error());
            session->setDiagnosticOutput([owner, output](std::string text) {
                (void)output.withService([&](ui::OutputService& service) {
                    (void)service.write(owner, "ai-diagnostics", std::move(text));
                });
            });
            return pr::completedTask();
        }, "loom.ai.diagnostic-output");
        return effect.hasValue() ? effect.value().ready() : pr::failedTask(effect.error());
    }, {pr::ServiceRequirement::of<ui::OutputService>({"ui.output"})});
    (void)owner.inject(child);
}

pr::Result<void> mountPorts(const pr::Context& root, const std::shared_ptr<SessionController>& session)
{
    pr::Runtime model([session](pr::Context context) {
        auto binding = context.provide<ModelPort>({modelKey}, session->model());
        if (!binding.hasValue()) return pr::failedTask(binding.error());
        auto source = context.provide<MaterialSourcePort>({materialSourceKey}, session->model());
        return source.hasValue() ? pr::completedTask() : pr::failedTask(source.error());
    }, {}, {pr::ServiceOutput::of<ModelPort>({modelKey}), pr::ServiceOutput::of<MaterialSourcePort>({materialSourceKey})});
    auto modelChild = root.inject(model);
    if (!modelChild.hasValue()) return pr::Result<void>::failure(modelChild.error());

    pr::Runtime agentContext([session](pr::Context context) {
        auto port = context.provide<AgentContextPort>({agentContextKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<AgentContextPort>({agentContextKey})});
    auto agentContextChild = root.inject(agentContext);
    if (!agentContextChild.hasValue()) return pr::Result<void>::failure(agentContextChild.error());

    pr::Runtime goalModel([session](pr::Context context) {
        auto port = context.provide<GoalModelPort>({goalModelKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<GoalModelPort>({goalModelKey})});
    auto goalModelChild = root.inject(goalModel);
    if (!goalModelChild.hasValue()) return pr::Result<void>::failure(goalModelChild.error());

    pr::Runtime reminderModel([session](pr::Context context) {
        auto port = context.provide<ReminderProposalModelPort>({reminderProposalModelKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<ReminderProposalModelPort>({reminderProposalModelKey})});
    const auto reminderModelChild = root.inject(reminderModel);
    if (!reminderModelChild.hasValue()) return pr::Result<void>::failure(reminderModelChild.error());

    pr::Runtime searchAuthorization([session](pr::Context context) {
        auto port = context.provide<WorkspaceSearchAuthorizationPort>({workspaceSearchAuthorizationKey}, session->model());
        if (!port.hasValue()) return pr::failedTask(port.error());
        auto query = context.provide<WorkspaceQueryAuthorizationPort>({workspaceQueryAuthorizationKey}, session->model());
        if (!query.hasValue()) return pr::failedTask(query.error());
        auto read = context.provide<WorkspaceReadAuthorizationPort>({workspaceReadAuthorizationKey}, session->model());
        if (!read.hasValue()) return pr::failedTask(read.error());
        auto readArtifact = context.provide<WorkspaceReadArtifactAuthorizationPort>({workspaceReadArtifactAuthorizationKey}, session->model());
        return readArtifact.hasValue() ? pr::completedTask() : pr::failedTask(readArtifact.error());
    }, {}, {pr::ServiceOutput::of<WorkspaceSearchAuthorizationPort>({workspaceSearchAuthorizationKey}),
            pr::ServiceOutput::of<WorkspaceQueryAuthorizationPort>({workspaceQueryAuthorizationKey}),
            pr::ServiceOutput::of<WorkspaceReadAuthorizationPort>({workspaceReadAuthorizationKey}),
            pr::ServiceOutput::of<WorkspaceReadArtifactAuthorizationPort>({workspaceReadArtifactAuthorizationKey})});
    const auto searchAuthorizationChild = root.inject(searchAuthorization);
    if (!searchAuthorizationChild.hasValue()) return pr::Result<void>::failure(searchAuthorizationChild.error());

    pr::Runtime skill([session](pr::Context context) {
        auto port = context.provide<SkillModelPort>({skillModelKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<SkillModelPort>({skillModelKey})});
    auto skillChild = root.inject(skill);
    if (!skillChild.hasValue()) return pr::Result<void>::failure(skillChild.error());

    pr::Runtime searchSkill([session](pr::Context context) {
        const auto port = context.provide<WorkspaceSearchSkillModelPort>({workspaceSearchSkillModelKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<WorkspaceSearchSkillModelPort>({workspaceSearchSkillModelKey})});
    const auto searchSkillChild = root.inject(searchSkill);
    if (!searchSkillChild.hasValue()) return pr::Result<void>::failure(searchSkillChild.error());

    pr::Runtime routing([session](pr::Context context) {
        auto port = context.provide<SkillRoutingPort>({skillRoutingKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<SkillRoutingPort>({skillRoutingKey})});
    auto routingChild = root.inject(routing);
    if (!routingChild.hasValue()) return pr::Result<void>::failure(routingChild.error());

    pr::Runtime review([session](pr::Context context) {
        auto port = context.provide<DelegatedReviewPort>({delegatedReviewKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<DelegatedReviewPort>({delegatedReviewKey})});
    auto reviewChild = root.inject(review);
    if (!reviewChild.hasValue()) return pr::Result<void>::failure(reviewChild.error());

    pr::Runtime workflow([session](pr::Context context) {
        auto receipts = context.consume<ActionReceiptPort>({actionReceiptsKey});
        if (!receipts.hasValue()) return pr::failedTask(receipts.error());
        auto publish = context.effect([context, session, ref = receipts.value()](pr::EffectSetupContext setup) {
            auto lookup = [ref](const QString& run, const QString& action) {
                ActionReceipt receipt;
                const auto access = ref.withService([&](ActionReceiptPort& port) { receipt = port.lookup(run, action); });
                return access.hasValue() ? receipt : ActionReceipt{};
            };
            auto gateway = loom_ai::materialWorkflow(session->model(), std::move(lookup), setup.cancellation());
            auto result = context.provide<WorkflowMaterialPort>({workflowMaterialKey}, gateway);
            return result.hasValue() ? pr::completedTask() : pr::failedTask(result.error());
        }, "loom.ai.workflow.receipts");
        return publish.hasValue() ? publish.value().ready() : pr::failedTask(publish.error());
    }, {pr::ServiceRequirement::of<ActionReceiptPort>({actionReceiptsKey})},
       {pr::ServiceOutput::of<WorkflowMaterialPort>({workflowMaterialKey})});
    auto workflowChild = root.inject(workflow);
    if (!workflowChild.hasValue()) return pr::Result<void>::failure(workflowChild.error());

    pr::Runtime planning([session](pr::Context context) {
        auto port = context.provide<PlanningPort>({planningKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<PlanningPort>({planningKey})});
    auto planChild = root.inject(planning);
    if (!planChild.hasValue()) return pr::Result<void>::failure(planChild.error());
    const auto planReviews = mountConnection<PlanReviewPort>(root, session, planReviewKey, &SessionController::planReviews);
    if (!planReviews.hasValue()) return planReviews;
    pr::Runtime questionModel([session](pr::Context context) {
        const auto port = context.provide<UserQuestionModelPort>({userQuestionModelKey}, session->model());
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<UserQuestionModelPort>({userQuestionModelKey})});
    const auto questionChild = root.inject(questionModel);
    if (!questionChild.hasValue()) return pr::Result<void>::failure(questionChild.error());
    const auto questions = mountConnection<UserQuestionPort>(root, session, userQuestionKey, &SessionController::userQuestions);
    if (!questions.hasValue()) return questions;

    pr::Runtime workflowModel([session](pr::Context context) {
        const std::shared_ptr<WorkflowStageModelPort> gateway(session, &session->workflows());
        const auto port = context.provide<WorkflowStageModelPort>({workflowStageModelKey}, gateway);
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<WorkflowStageModelPort>({workflowStageModelKey})});
    const auto workflowModelChild = root.inject(workflowModel);
    if (!workflowModelChild.hasValue()) return pr::Result<void>::failure(workflowModelChild.error());
    const auto templates = mountConnection<WorkflowTemplatePort>(root, session, workflowTemplateKey, &SessionController::workflows);
    if (!templates.hasValue()) return templates;

    pr::Runtime teamModel([session](pr::Context context) {
        const std::shared_ptr<TeamTextModelPort> gateway(session, &session->teamText());
        const auto port = context.provide<TeamTextModelPort>({teamTextModelKey}, gateway);
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<TeamTextModelPort>({teamTextModelKey})});
    const auto teamModelChild = root.inject(teamModel);
    if (!teamModelChild.hasValue()) return pr::Result<void>::failure(teamModelChild.error());
    const auto team = mountConnection<TeamTextPort>(root, session, teamTextKey, &SessionController::teamText);
    if (!team.hasValue()) return team;
    const auto teamBoard = mountConnection<TeamTextBoardPort>(root, session, teamTextBoardKey, &SessionController::teamBoard);
    if (!teamBoard.hasValue()) return teamBoard;

    const auto files = mountConnection<WorkspaceFilesPort>(root, session, workspaceFilesKey, &SessionController::files);
    if (!files.hasValue()) return files;
    const auto browser = mountConnection<WorkspaceBrowserPort>(root, session, workspaceBrowserKey, &SessionController::fileBrowser);
    if (!browser.hasValue()) return browser;
    const auto search = mountConnection<WorkspaceSearchPort>(root, session, workspaceSearchKey, &SessionController::fileSearch);
    if (!search.hasValue()) return search;
    const auto searchTool = mountConnection<WorkspaceSearchToolPort>(root, session, workspaceSearchToolKey,
        &SessionController::fileSearch, &loom_ai::WorkspaceSearchConnection::detachTool);
    if (!searchTool.hasValue()) return searchTool;
    const auto query = mountConnection<WorkspaceQueryPort>(root, session, workspaceQueryKey, &SessionController::fileSearch,
        &loom_ai::WorkspaceSearchConnection::detachQuery);
    if (!query.hasValue()) return query;
    const auto read = mountConnection<WorkspaceReadToolPort>(root, session, workspaceReadToolKey, &SessionController::fileSearch,
        &loom_ai::WorkspaceSearchConnection::detachRead);
    if (!read.hasValue()) return read;
    const auto searchArtifact = mountConnection<WorkspaceSearchArtifactPort>(root, session, workspaceSearchArtifactKey,
        &SessionController::fileSearch, &loom_ai::WorkspaceSearchConnection::detachArtifact);
    if (!searchArtifact.hasValue()) return searchArtifact;
    const auto readArtifact = mountConnection<WorkspaceReadArtifactPort>(root, session, workspaceReadArtifactKey,
        &SessionController::fileSearch, &loom_ai::WorkspaceSearchConnection::detachReadArtifact);
    if (!readArtifact.hasValue()) return readArtifact;
    const auto reviewFiles = mountConnection<WorkspaceReviewPort>(root, session, workspaceReviewKey, &SessionController::fileReview);
    if (!reviewFiles.hasValue()) return reviewFiles;
    const auto media = mountConnection<WorkspaceMediaPort>(root, session, workspaceMediaKey, &SessionController::fileMedia);
    if (!media.hasValue()) return media;
    pr::Runtime goalControlModel([session](pr::Context context) {
        const std::shared_ptr<GoalControlModelPort> gateway(session, &session->goalAgent());
        const auto port = context.provide<GoalControlModelPort>({goalControlModelKey}, gateway);
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<GoalControlModelPort>({goalControlModelKey})});
    const auto goalControlModelChild = root.inject(goalControlModel);
    if (!goalControlModelChild.hasValue()) return pr::Result<void>::failure(goalControlModelChild.error());
    const auto goals = mountConnection<GoalRoundPort>(root, session, goalRoundKey, &SessionController::goalAgent);
    if (!goals.hasValue()) return goals;
    const auto controlGoals = mountConnection<GoalControlRoundPort>(root, session, goalControlRoundKey, &SessionController::goalAgent,
        &loom_ai::GoalConnection::detachControl);
    if (!controlGoals.hasValue()) return controlGoals;
    pr::Runtime goalSearchModel([session](pr::Context context) {
        const std::shared_ptr<GoalWorkspaceSearchModelPort> gateway(session, &session->goalAgent());
        const auto port = context.provide<GoalWorkspaceSearchModelPort>({goalWorkspaceSearchModelKey}, gateway);
        return port.hasValue() ? pr::completedTask() : pr::failedTask(port.error());
    }, {}, {pr::ServiceOutput::of<GoalWorkspaceSearchModelPort>({goalWorkspaceSearchModelKey})});
    const auto goalSearchModelChild = root.inject(goalSearchModel);
    if (!goalSearchModelChild.hasValue()) return pr::Result<void>::failure(goalSearchModelChild.error());
    const auto goalSearch = mountConnection<GoalWorkspaceSearchRoundPort>(root, session, goalWorkspaceSearchRoundKey,
        &SessionController::goalAgent, &loom_ai::GoalConnection::detachSearchRound);
    if (!goalSearch.hasValue()) return goalSearch;
    const auto goalSearchTool = mountConnection<WorkspaceSearchToolPort>(root, session, workspaceSearchToolKey,
        &SessionController::goalAgent, &loom_ai::GoalConnection::detachSearchTool);
    if (!goalSearchTool.hasValue()) return goalSearchTool;
    const auto schedules = mountConnection<ScheduledWorkflowPort>(root, session, scheduledWorkflowKey, &SessionController::scheduledWorkflows);
    if (!schedules.hasValue()) return schedules;
    const auto recurringSchedules = mountConnection<ScheduledWorkflowCalendarPort>(root, session, scheduledWorkflowCalendarKey,
        &SessionController::scheduledWorkflows, &loom_ai::ScheduledWorkflowConnection::detachCalendar);
    if (!recurringSchedules.hasValue()) return recurringSchedules;
    const auto scheduleTools = mountConnection<HarnessPort>(root, session, harnessKey, &SessionController::scheduledWorkflows,
        &loom_ai::ScheduledWorkflowConnection::detachTools);
    if (!scheduleTools.hasValue()) return scheduleTools;

    pr::Runtime connection([session](pr::Context context) {
        auto route = context.consume<AgentPort>({agentKey});
        if (!route.hasValue()) return pr::failedTask(route.error());
        auto effect = context.effect([session, agent = route.value()](pr::EffectSetupContext setup) {
            session->attachAgent(agent, setup.cancellation());
            return status(setup.addCleanup([session] {
                session->detachAgent();
                return pr::completedTask();
            }));
        }, "loom.ai.agent.connection");
        return effect.hasValue() ? effect.value().ready() : pr::failedTask(effect.error());
    }, {pr::ServiceRequirement::of<AgentPort>({agentKey})});
    auto connectionChild = root.inject(connection);
    return connectionChild.hasValue() ? pr::Result<void>::success() : pr::Result<void>::failure(connectionChild.error());
}

pr::Task<void> registerPage(const pr::Context& ctx, const std::shared_ptr<SessionController>& session,
    const std::shared_ptr<pr::qt::QtScheduler>& scheduler)
{
    auto pages = ctx.consume<ui::UiPagesService>({"ui.pages"});
    auto commands = ctx.consume<ui::CommandService>({"ui.commands"});
    if (!pages.hasValue()) return pr::failedTask(pages.error());
    if (!commands.hasValue()) return pr::failedTask(commands.error());
    std::optional<pr::Result<ui::PageHandle>> page;
    auto accessed = pages.value().withService([&](ui::UiPagesService& service) {
        page.emplace(service.add(ctx, {"conversation", "AI", "loom.ai.llm", [session] { return session->createPage(); }}));
    });
    if (!accessed.hasValue()) return pr::failedTask(accessed.error());
    if (!page->hasValue()) return pr::failedTask(page->error());
    auto handle = page->value();
    std::optional<pr::Result<ui::CommandHandle>> command;
    auto commandAccess = commands.value().withService([&](ui::CommandService& service) {
        command.emplace(service.add(ctx, {"open", "Open AI conversation",
            [handle] { return status(handle.navigate()); }, {}}));
    });
    if (!commandAccess.hasValue()) return pr::failedTask(commandAccess.error());
    if (!command->hasValue()) return pr::failedTask(command->error());
    auto ready = pr::Promise<void>{};
    auto remaining = std::make_shared<int>(2);
    for (auto task : {handle.ready(), command->value().ready()}) {
        task.thenOn(scheduler, [ready, remaining](const pr::Result<void>& result) {
            if (!result.hasValue()) ready.reject(result.error());
            else if (--*remaining == 0) ready.resolve();
        });
    }
    return ready.task();
}
}

class LlmInstance final : public QObject, public pr::module::IQtInstanceV1 {
    Q_OBJECT
    Q_INTERFACES(plugin_runtime::module::IQtInstanceV1)
public:
    pr::Task<void> activate(pr::Context ctx) override
    {
        const auto config = QByteArray::fromStdString(ctx.config());
        auto doc = config.trimmed().isEmpty() ? QJsonDocument(QJsonObject{}) : QJsonDocument::fromJson(config);
        auto history = doc.object().value("historyDir");
        if (!doc.isObject() || (!history.isUndefined() && (!history.isString() || !QDir::isAbsolutePath(history.toString()))))
            return pr::failedTask(pr::makeError(pr::ErrorCode::ConfigInvalid, "historyDir must be an absolute directory"));
        const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const auto location = history.isUndefined()
            ? loom_ai::defaultHistoryLocation(profile, QCoreApplication::arguments())
            : loom_ai::HistoryLocation{history.toString(), {}};
        auto session = std::make_shared<SessionController>(location.directory, nullptr, location.choiceFile, profile);
        scheduler_ = std::make_shared<pr::qt::QtScheduler>(this);
        auto lifetime = ctx.effect([session](pr::EffectSetupContext setup) {
            session->bindTo(setup.cancellation());
            return status(setup.addCleanup([session] { return session->stop(); }));
        }, "loom.ai.session");
        if (!lifetime.hasValue()) return pr::failedTask(lifetime.error());
        mountDiagnosticOutput(ctx, session);
        auto ports = mountPorts(ctx, session);
        if (!ports.hasValue()) return pr::failedTask(ports.error());
        auto reminders = session->reminders().mount(ctx);
        if (!reminders.hasValue()) return pr::failedTask(reminders.error());
        auto presets = session->presets()->mount(ctx);
        if (!presets.hasValue()) return pr::failedTask(presets.error());
        return registerPage(ctx, session, scheduler_);
    }
private:
    std::shared_ptr<pr::qt::QtScheduler> scheduler_;
};

class LlmFactory final : public QObject, public pr::module::IQtPluginV1, public pr::module::IQtPluginDataUninstallV1 {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.pluginruntime.IQtPluginV1/1.0" FILE "plugin_runtime_plugin_metadata.json")
    Q_INTERFACES(plugin_runtime::module::IQtPluginV1 plugin_runtime::module::IQtPluginDataUninstallV1)
public:
    QStringList pluginIds() const override { return {QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID)}; }
    QObject* create(const QString& id) override
    { return id == QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID) ? new LlmInstance : nullptr; }
    pr::Result<void> deleteLocalData(const QString& pluginId, const QStringList& configurations) override
    {
        if (pluginId != QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID))
            return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigInvalid, "Wrong plugin ID for AI data removal"));
        const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        return loom_ai::deleteLlmLocalData(profile, configurations, true);
    }
};
#include "plugin.moc"
