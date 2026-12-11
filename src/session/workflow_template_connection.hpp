#pragma once

#include "history_store.hpp"
#include "model_gateway.hpp"
#include <loom_ai/workflow_template.hpp>
#include <plugin_runtime/service.hpp>
#include <QHash>
#include <QSet>

namespace loom::ai::ui { struct Message; }

namespace loom_ai {
inline constexpr char workflowTemplatePreset[] = "workflow-template";

class SessionController;

class WorkflowTemplateConnection final : public ports::WorkflowStageModelPort {
public:
    explicit WorkflowTemplateConnection(SessionController& owner) : owner_(owner) {}

    void attach(plugin_runtime::ServiceRef<ports::WorkflowTemplatePort>, plugin_runtime::CancellationToken);
    void detach();
    void interrupt(const QString& conversation = {}, const QString& workspace = {});
    void selectRecords(QVector<HistoryWorkflow>);
    void decorate(QVector<loom::ai::ui::Message>&) const;
    QVector<ports::WorkflowTemplateDefinition> templates() const;
    bool busy() const { return !active_.isEmpty() || !inspecting_.isEmpty() || cancellingScheduled_ != 0; }
    bool busyFor(const QString& conversation) const { return active_.contains(conversation); }
    bool offersSchedule(const QString& templateId) const;
    bool startScheduled(HistoryWorkflow);
    void pollExpiry();
    void interruptSchedule(const QString& conversation, const QString& workspace, const QString& scheduleId);
    void revokeScheduled(const ports::WorkflowRunIdentity&);

    void start(const QString& templateId, const QVector<ports::WorkflowTextField>&);
    void resume(const ports::WorkflowRunIdentity&);
    void cancel(const ports::WorkflowRunIdentity&);
    void cancelFor(const QString& conversation);

    ports::Task generate(ports::WorkflowStagePrompt, plugin_runtime::CancellationToken,
                         std::shared_ptr<QJsonObject>) override;

private:
    struct Operation;
    struct StageCall;
    using OperationPtr = std::shared_ptr<Operation>;
    using StageCallPtr = std::shared_ptr<StageCall>;

    ModelConfig modelConfig() const;
    HistoryScheduledRoute executionRoute() const;
    bool available() const;
    bool canStartHere() const;
    bool conversationIdle(const QString&) const;
    bool current(const OperationPtr&) const;
    bool canSend(const OperationPtr&) const;
    bool canContinue(const OperationPtr&) const;
    bool sameRoute(const HistoryWorkflow&) const;
    bool scheduleAvailable(const HistoryWorkflow&) const;
    bool inView(const HistoryWorkflow&) const;
    const HistoryWorkflow* find(const ports::WorkflowRunIdentity&) const;
    void reconcile();
    void update(const OperationPtr&, const ports::WorkflowRunSnapshot&, bool final, const QString& error = {},
                bool inspectedTerminal = false);
    void drive(const OperationPtr&, bool starting);
    void claim(const OperationPtr&, bool starting);
    void resumeFromCheckpoint(const OperationPtr&);
    void finish(const OperationPtr&, const QString& error = {});
    void agentCallSettled(const OperationPtr&);
    void noteSnapshot(const ports::WorkflowRunSnapshot&);
    void runStage(const OperationPtr&, const StageCallPtr&, ModelRequest, QByteArray digest);

    SessionController& owner_;
    std::optional<plugin_runtime::ServiceRef<ports::WorkflowTemplatePort>> service_;
    plugin_runtime::CancellationToken binding_;
    quint64 generation_ = 0;
    int cancellingScheduled_ = 0;
    QVector<ports::WorkflowTemplateDefinition> definitions_;
    QVector<HistoryWorkflow> records_;
    QHash<QString, OperationPtr> active_;
    QSet<QString> inspected_, inspecting_;
};
}
