#pragma once

#include "skill_route.hpp"
#include "history_store.hpp"
#include "workspace_search_admission.hpp"
#include <loom_ai/agent_context.hpp>
#include <loom_ai/conversation_goal.hpp>
#include <loom_ai/goal_control.hpp>
#include <loom_ai/goal_workspace_search.hpp>
#include <loom_ai/team_text.hpp>
#include <loom_ai/reminder_proposal.hpp>
#include <loom_ai/material_source.hpp>
#include <loom_ai/workflow_material.hpp>
#include <loom_ai/action_receipts.hpp>
#include <loom_ai/delegated_review.hpp>
#include <loom_ai/skills.hpp>
#include <loom_ai/workspace_search_skill.hpp>
#include <loom_ai/planning.hpp>
#include <loom_ai/user_question.hpp>
#include <plugin_runtime/service.hpp>
#include <QObject>
#include <QSet>

namespace loom_ai {

class ModelDispatch final : public QObject, public ports::ModelPort, public ports::AgentContextPort, public ports::MaterialSourcePort, public ports::PlanningPort,
                            public ports::DelegatedReviewPort, public ports::SkillModelPort, public ports::SkillRoutingPort,
                            public ports::GoalModelPort, public ports::ReminderProposalModelPort, public ports::WorkspaceSearchAuthorizationPort,
                            public ports::WorkspaceQueryAuthorizationPort, public ports::WorkspaceReadAuthorizationPort,
                            public ports::WorkspaceReadArtifactAuthorizationPort, public ports::UserQuestionModelPort,
                            public ports::WorkspaceSearchSkillModelPort {
public:
    using Runner = std::function<ModelResult(const ModelRequest&, const Cancelled&, const TextDelta&)>;
    using Meter = std::function<std::optional<ModelTokenBudget>(const ModelRequest&, const Cancelled&)>;
    explicit ModelDispatch(QObject* parent = nullptr);
    ModelDispatch(Runner runner, QObject* parent);
    ModelDispatch(Runner runner, Meter meter, QObject* parent);
    ~ModelDispatch() override;

    struct WorkflowTask {
        QString taskId;
        QSet<QString> runs;
        QHash<QString, QSet<QString>> priorApprovals;
        QSet<QString> decidedRuns;
        std::function<bool()> permissionCurrent;
    };
    void admit(const QString& runId, ModelRequest baseline, QVector<ports::Material> materials,
               QSet<QString> remotelyPermitted, plugin_runtime::CancellationToken stop, QString presetId = {}, WorkflowTask task = {},
               std::function<bool()> skillAvailable = {}, SkillRoutingAdmission routing = {}, bool agentContext = false);
    bool admitGoal(ports::GoalRoundId id, ModelConfig config, QString objective, QStringList previousReports,
                   plugin_runtime::CancellationToken stop);
    bool matchesGoalReply(const ports::GoalRoundId&, const ports::GoalRoundReply&) const;
    bool admitGoalControl(ports::GoalControlScope, ModelConfig, ports::GoalControlSnapshot, QStringList previousReports,
                          plugin_runtime::CancellationToken);
    ports::Task generateGoalControl(ports::GoalControlStep, plugin_runtime::CancellationToken,
                                    std::shared_ptr<ports::GoalControlStepReply>);
    bool resolveGoalControl(const ports::GoalControlCall&, const ports::GoalControlSnapshot&,
                            plugin_runtime::CancellationToken, ports::GoalControlReceipt&);
    bool matchesGoalControlReply(const ports::GoalControlScope&, const ports::GoalControlRoundResult&) const;
    bool admitGoalWorkspaceSearch(ports::GoalWorkspaceSearchRequest, ModelConfig, ports::GoalControlSnapshot,
                                  ports::WorkspaceSearchScope, QStringList previousReports, plugin_runtime::CancellationToken,
                                  std::function<bool()> current);
    ports::Task generateGoalWorkspaceSearch(ports::GoalWorkspaceSearchStep, plugin_runtime::CancellationToken,
                                             std::shared_ptr<ports::GoalWorkspaceSearchStepReply>);
    plugin_runtime::Result<ports::WorkspaceSearchAction> reserveGoalWorkspaceSearch(const ports::GoalWorkspaceSearchInvocation&,
        const ports::GoalControlSnapshot&, plugin_runtime::CancellationToken);
    bool settleGoalWorkspaceSearch(const ports::GoalWorkspaceSearchInvocation&, const ports::GoalControlSnapshot&,
                                   const ports::ToolReply&, plugin_runtime::CancellationToken, ports::GoalWorkspaceSearchReceipt&);
    bool matchesGoalWorkspaceSearchReply(const ports::GoalWorkspaceSearchRequest&, const ports::GoalWorkspaceSearchRoundResult&) const;
    std::optional<HistoryGoalSearchResult> goalWorkspaceSearchResult(const ports::GoalWorkspaceSearchRequest&) const;
    bool admitUserQuestion(ports::UserQuestionScope, ModelRequest baseline, QJsonArray continuation,
                           plugin_runtime::CancellationToken);
    std::optional<HistoryUserQuestionWire> userQuestionWire(const QString& runId, const ports::UserQuestionBatch&) const;
    bool matchesUserQuestionAnswer(const QString& runId, const QString& text) const;
    bool admitReminderProposal(const QString& id, ModelConfig, QString input, std::optional<qint64> explicitAt, QJsonArray reminders,
                               plugin_runtime::CancellationToken);
    std::optional<ports::ReminderProposal> reminderProposal(const QString& id) const;
    bool admitWorkspaceSearch(QString runId, ModelRequest baseline, ports::WorkspaceSearchScope scope,
                              plugin_runtime::CancellationToken stop, std::function<bool()> scopeCurrent,
                              std::function<bool()> patternsCurrent = {}, std::function<bool()> readCurrent = {});
    bool admitWorkspaceSearchSkill(QString runId, QString exactPreset, QString literalGeneration, ModelRequest baseline,
                                   ports::WorkspaceSearchScope, plugin_runtime::CancellationToken, std::function<bool()> current);
    ports::Task activate(ports::WorkspaceSearchSkillActivation, plugin_runtime::CancellationToken) override;
    bool approveWorkspaceSearch(const QString& runId, const QString& actionId, bool allow, bool retainOriginal = false);
    bool workspaceReadApproval(const QString& runId, const QString& actionId) const;
    QString workspaceSearchApprovalLabel(const QString& runId, const QString& actionId) const;
    std::optional<WorkspaceSearchResult> workspaceSearchResult(const QString& runId) const;
    bool matchesWorkspaceSearchSkillAnswer(const QString& runId, const ports::AgentReply&) const;
    std::optional<WorkspaceQuerySearchResult> workspaceQueryResult(const QString& runId) const;
    std::optional<ports::WorkspaceSearchArtifactKey> workspaceSearchArtifactKey(const QString& runId) const;
    std::optional<RetainedWorkspaceRead> retainedWorkspaceRead(const QString& runId) const;
    std::optional<QByteArray> openWorkspaceReadArtifact(const plugin_runtime::ServiceRef<ports::WorkspaceReadArtifactPort>&,
                                                        const ports::WorkspaceReadArtifactKey&);
    void release(const QString& runId);
    void invalidateContextMeasurements();
    ModelUsage usage(const QString& runId) const;
    bool matchesRoutedAnswer(const QString& runId, const ports::AgentReply&) const;
    bool approveMaterial(const QString& runId, const QString& actionId, bool allow);
    QString materialApprovalLabel(const QString& runId, const QString& actionId) const;
    plugin_runtime::Result<QString> prepare(const QString& runId, const QString& actionId,
                                            const ports::Material& metadata) override;
    plugin_runtime::Result<ports::Material> checkout(const QString& runId, const QString& actionId,
                                                    const QString& ticket) override;
    void discard(const QString& runId, const QString& actionId, const QString& ticket) override;
    plugin_runtime::Result<ports::WorkspaceSearchTicket> prepare(const ports::WorkspaceSearchAction&) override;
    plugin_runtime::Result<ports::WorkspaceSearchScope> checkout(const ports::WorkspaceSearchAction&, const QString& ticket) override;
    plugin_runtime::Result<void> complete(const ports::WorkspaceSearchReceipt&, const QString& ticket, const ports::WorkspaceMatches&) override;
    void discard(const ports::WorkspaceSearchAction&, const QString& ticket) override;
    plugin_runtime::Result<ports::WorkspaceSearchTicket> prepare(const ports::WorkspaceQueryAction&) override;
    plugin_runtime::Result<ports::WorkspaceSearchScope> checkout(const ports::WorkspaceQueryAction&, const QString& ticket) override;
    plugin_runtime::Result<void> complete(const ports::WorkspaceQueryReceipt&, const QString& ticket, const ports::WorkspaceQueryResult&) override;
    void discard(const ports::WorkspaceQueryAction&, const QString& ticket) override;
    plugin_runtime::Result<ports::WorkspaceReadTicket> prepare(const ports::WorkspaceReadAction&) override;
    plugin_runtime::Result<ports::WorkspaceReadSelection> checkout(const ports::WorkspaceReadAction&, const QString& ticket) override;
    plugin_runtime::Result<void> complete(const ports::WorkspaceReadReceipt&, const QString& ticket, const ports::WorkspaceText&) override;
    void discard(const ports::WorkspaceReadAction&, const QString& ticket) override;
    plugin_runtime::Result<bool> retain(const ports::WorkspaceReadAction&, const ports::WorkspaceReadTicket&,
                                        const ports::WorkspaceReadSelection&) override;
    plugin_runtime::Result<void> publish(const ports::WorkspaceReadReceipt&, const QString& ticket,
                                         const ports::WorkspaceReadArtifactKey&) override;
    plugin_runtime::Result<void> authorizeOpen(const ports::WorkspaceReadArtifactKey&) override;
    ports::Task generate(ports::ModelStep step, ports::Delta delta,
                         std::shared_ptr<ports::ModelReply> output) override;
    ports::Task generate(ports::UserQuestionScope, ports::ModelStep, ports::Delta,
                         std::shared_ptr<ports::ModelReply>) override;
    ports::Task generateWorkflowStage(QString runId, ModelRequest request, plugin_runtime::CancellationToken,
                                       std::shared_ptr<QJsonObject>);
    ports::Task generateTeamTextRole(const ports::TeamTextModelRequest&, QString frozenText, ModelConfig frozenConfig,
                                    plugin_runtime::CancellationToken, std::shared_ptr<ports::TeamTextModelReply>,
                                    std::shared_ptr<ModelUsage>, std::function<bool()> permissionCurrent,
                                    plugin_runtime::CancellationToken parentStop);
    ports::Task measure(ports::ModelStep, int omittedPairs, std::shared_ptr<ports::AgentContextMeasurement>) override;
    ports::Task generateMeasured(QString runId, QString preparedCall, plugin_runtime::CancellationToken,
                                 ports::Delta, std::shared_ptr<ports::ModelReply>) override;
    ports::Task plan(const QString& runId, plugin_runtime::CancellationToken cancel, std::shared_ptr<ports::PlanReply>) override;
    ports::Task review(QString parentRunId, QString childId, plugin_runtime::CancellationToken cancel,
                       ports::Delta delta, std::shared_ptr<ports::AgentReply> output) override;
    ports::Task generateWithSkill(QString runId, QString presetId, QString instructions, plugin_runtime::CancellationToken,
                                  ports::Delta, std::shared_ptr<ports::AgentReply>) override;
    ports::Task choose(QString runId, QVector<ports::SkillRouteChoice>, plugin_runtime::CancellationToken,
                       ports::Delta, std::shared_ptr<ports::ModelReply>) override;
    ports::Task apply(QString runId, QString presetId, QString instructions, plugin_runtime::CancellationToken,
                      ports::Delta, std::shared_ptr<ports::ModelReply>) override;
    ports::Task evaluate(ports::GoalRoundId, plugin_runtime::CancellationToken,
                         std::shared_ptr<ports::GoalRoundReply>) override;
    ports::Task evaluate(QString id, plugin_runtime::CancellationToken, std::shared_ptr<ports::ReminderProposal>) override;
    ports::Task generateConversationTitle(const ModelConfig&, const QString& firstPrompt, plugin_runtime::CancellationToken,
                                          std::shared_ptr<ports::ModelReply> output);
    ports::Task shutdown();

private:
    friend class MaterialWorkflow;
    bool freezeGoalControl(ports::GoalControlScope, ModelConfig, ports::GoalControlSnapshot, QStringList,
                           plugin_runtime::CancellationToken, bool workspaceSearch);
    ports::Task generateGoalStep(ports::GoalWorkspaceSearchStep, plugin_runtime::CancellationToken,
                                 std::shared_ptr<ports::GoalWorkspaceSearchStepReply>, std::shared_ptr<ports::GoalControlStepReply>);
    ports::Task send(ports::ModelStep, ports::Delta, std::shared_ptr<ports::ModelReply>, std::shared_ptr<ports::PlanReply>);
    ports::Task runCurrentText(const QString& id, const QString& expectedPreset, QString instructions,
                               plugin_runtime::CancellationToken, ports::Delta, std::shared_ptr<ports::AgentReply>);
    ports::Task route(QString id, std::optional<QVector<ports::SkillRouteChoice>> choices, QString preset, QString instructions,
                      plugin_runtime::CancellationToken, ports::Delta, std::shared_ptr<ports::ModelReply>);
    std::shared_ptr<WorkspaceSearchAdmission> workspaceSearch(const QString& runId) const;
    struct State;
    std::shared_ptr<State> state_;
};

using ReceiptLookup = std::function<ports::ActionReceipt(const QString&, const QString&)>;
std::shared_ptr<ports::WorkflowMaterialPort> materialWorkflow(std::shared_ptr<ModelDispatch> owner, ReceiptLookup lookup,
                                                            plugin_runtime::CancellationToken binding = {});

} // namespace loom_ai
