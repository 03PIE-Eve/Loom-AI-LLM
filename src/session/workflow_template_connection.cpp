#include "workflow_template_connection.hpp"

#include "session_controller.hpp"
#include <QDateTime>
#include <QUuid>
#include <algorithm>

namespace loom_ai {
namespace {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;
using namespace ports;

bool terminal(WorkflowStatus status)
{
    return status == WorkflowStatus::Completed || status == WorkflowStatus::Failed || status == WorkflowStatus::Cancelled;
}

bool resumable(WorkflowStatus status)
{
    return status == WorkflowStatus::Interrupted || status == WorkflowStatus::Pending;
}

QString inspectionKey(const WorkflowRunIdentity& identity)
{
    return identity.owner.historyId + QChar(0) + identity.owner.runId;
}

pr::ErrorInfo inactiveStage()
{
    return pr::makeError(pr::ErrorCode::OperationCancelled, "Workflow stage authorization is no longer active");
}

QString workflowFailure()
{
    return QObject::tr("工作流未完成。请检查当前模型是否支持结构化输出。");
}

std::optional<HistoryOutcome> diagnosticOutcome(WorkflowStatus status)
{
    switch (status) {
    case WorkflowStatus::Completed: return HistoryOutcome::Completed;
    case WorkflowStatus::Cancelled: return HistoryOutcome::Cancelled;
    case WorkflowStatus::Failed: return HistoryOutcome::Failed;
    default: return {};
    }
}

void stopSnapshot(WorkflowRunSnapshot& snapshot, WorkflowStatus status)
{
    snapshot.status = status;
    snapshot.report.clear();
    for (auto& stage : snapshot.stages) {
        if (stage.status == WorkflowStatus::Completed) continue;
        stage.status = status;
        for (auto& member : stage.members) member.status = status;
        break;
    }
}
}

struct WorkflowTemplateConnection::Operation {
    QString conversation;
    quint64 generation = 0;
    std::optional<HistoryWorkflow> record;
    pr::CancellationSource stop;
    QSet<QString> requestedStages;
    bool cancelling = false;
    int agentCalls = 0;
    std::optional<QString> finishAfterDrain;
};

struct WorkflowTemplateConnection::StageCall {
    WorkflowStagePrompt prompt;
    pr::CancellationToken token;
    std::shared_ptr<QJsonObject> output;
    pr::Promise<void> done;
};

void WorkflowTemplateConnection::attach(pr::ServiceRef<WorkflowTemplatePort> service, pr::CancellationToken lifetime)
{
    interrupt();
    ++generation_;
    binding_ = std::move(lifetime);
    service_ = std::move(service);
    definitions_.clear();
    (void)service_->withService([this](WorkflowTemplatePort& port) {
        for (const auto& entry : port.templates()) {
            if (entry.id == "requirements-coverage/v1" && !entry.label.trimmed().isEmpty() && entry.fields.size() == 2 &&
                entry.fields[0].id == "requirements" && entry.fields[1].id == "proposal" &&
                !entry.fields[0].label.trimmed().isEmpty() && !entry.fields[1].label.trimmed().isEmpty()) {
                definitions_.append(entry);
                break;
            }
        }
    });
    inspected_.clear();
    reconcile();
    owner_.render();
}

void WorkflowTemplateConnection::detach()
{
    interrupt();
    ++generation_;
    service_.reset();
    definitions_.clear();
    inspected_.clear();
    owner_.render();
}

void WorkflowTemplateConnection::interrupt(const QString& conversation, const QString& workspace)
{
    for (const auto& operation : active_) {
        if ((conversation.isEmpty() && workspace.isEmpty()) ||
            (!conversation.isEmpty() && operation->conversation == conversation) ||
            (!workspace.isEmpty() && operation->record && operation->record->request.identity.owner.workspaceId == workspace))
            operation->stop.requestCancel();
    }
}

ModelConfig WorkflowTemplateConnection::modelConfig() const
{
    const auto& settings = owner_.settings_;
    return {settings.provider == "vllm" ? ModelProvider::Vllm : ModelProvider::Replay, settings.model, QUrl(settings.endpoint)};
}

HistoryScheduledRoute WorkflowTemplateConnection::executionRoute() const
{
    const auto& settings = owner_.settings_;
    return {settings.provider, settings.model, QUrl(settings.endpoint).toString()};
}

bool WorkflowTemplateConnection::available() const
{
    return service_ && !binding_.isCancellationRequested() && !owner_.stopping_ && !definitions_.isEmpty();
}

bool WorkflowTemplateConnection::offersSchedule(const QString& templateId) const
{
    return available() && supportsWorkflowStages(modelConfig()) && definitions_.front().id == templateId;
}

QVector<WorkflowTemplateDefinition> WorkflowTemplateConnection::templates() const
{
    return owner_.open_ && !owner_.filter_.archived && available() && supportsWorkflowStages(modelConfig()) ? definitions_ :
                                                                                                           QVector<WorkflowTemplateDefinition>{};
}

bool WorkflowTemplateConnection::canStartHere() const
{
    return owner_.open_ && owner_.page_ && owner_.historyReady_ && !owner_.stopping_ && !owner_.filter_.archived &&
        conversationIdle(owner_.selected_);
}

bool WorkflowTemplateConnection::conversationIdle(const QString& id) const
{
    return !owner_.workflowBusyFor(id) && !owner_.runs_.contains(id) && !owner_.admitting_.contains(id) &&
        !owner_.goalAgent_.busyFor(id) && !owner_.planReviews_.busyFor(id) && !owner_.userQuestions_.busyFor(id) &&
        !owner_.userQuestions_.waitingFor(id) && !owner_.schedules_.busyFor(id);
}

bool WorkflowTemplateConnection::current(const OperationPtr& operation) const
{
    return active_.value(operation->conversation) == operation;
}

bool WorkflowTemplateConnection::canSend(const OperationPtr& operation) const
{
    return current(operation) && operation->record && !operation->cancelling && !operation->stop.token().isCancellationRequested() &&
        operation->generation == generation_ && available() && sameRoute(*operation->record) && scheduleAvailable(*operation->record);
}

bool WorkflowTemplateConnection::canContinue(const OperationPtr& operation) const
{
    return canSend(operation) && (operation->record->schedule || inView(*operation->record));
}

bool WorkflowTemplateConnection::scheduleAvailable(const HistoryWorkflow& record) const
{
    if (!record.schedule) return true;
    const auto& schedule = *record.schedule;
    const auto& scope = schedule.occurrence.scope;
    return schedule.dispatchStarted && QDateTime::currentMSecsSinceEpoch() < schedule.expiresAtUtcMs &&
        !scope.isEmpty() && (scope == owner_.schedules_.templateScope() || scope == owner_.schedules_.templateScope(true));
}

bool WorkflowTemplateConnection::sameRoute(const HistoryWorkflow& record) const
{
    const auto config = modelConfig();
    return record.provider == owner_.settings_.provider && record.model == config.model && QUrl(record.endpoint) == config.endpoint &&
        supportsWorkflowStages(config);
}

bool WorkflowTemplateConnection::inView(const HistoryWorkflow& record) const
{
    const auto& scope = record.request.identity.owner;
    return owner_.open_ && owner_.historyReady_ && owner_.page_ && !owner_.stopping_ && !owner_.filter_.archived && !record.revoked &&
        owner_.selected_ == scope.conversationId && owner_.selectedWorkspaceId_ == scope.workspaceId;
}

const HistoryWorkflow* WorkflowTemplateConnection::find(const WorkflowRunIdentity& identity) const
{
    for (const auto& record : records_)
        if (sameWorkflowIdentity(record.request.identity, identity)) return &record;
    return nullptr;
}

void WorkflowTemplateConnection::selectRecords(QVector<HistoryWorkflow> records)
{
    records_ = std::move(records);
    reconcile();
}

void WorkflowTemplateConnection::decorate(QVector<ui::Message>& transcript) const
{
    for (const auto& record : records_) {
        const auto& identity = record.request.identity;
        if (identity.owner.conversationId != owner_.selected_) continue;
        const auto entry = std::find_if(transcript.begin(), transcript.end(), [&](const ui::Message& message) {
            return message.runId == identity.owner.runId && message.kind == ui::Message::Kind::Tool;
        });
        if (entry == transcript.end()) continue;
        const auto active = active_.value(identity.owner.conversationId);
        const bool ownsActive = active && !active->cancelling && active->record &&
            sameWorkflowIdentity(active->record->request.identity, identity);
        const bool idle = inView(record) && canStartHere() && !inspecting_.contains(inspectionKey(identity));
        const bool pending = resumable(record.snapshot.status);
        entry->workflow = ui::WorkflowRunView{record.snapshot, idle && pending && available() && sameRoute(record) && scheduleAvailable(record),
                                             inView(record) && ((idle && pending) || ownsActive)};
    }
}

void WorkflowTemplateConnection::start(const QString& templateId, const QVector<WorkflowTextField>& fields)
{
    const auto listed = templates();
    if (!canStartHere() || listed.isEmpty() || listed.front().id != templateId || fields.size() != 2 ||
        fields[0].id != listed.front().fields[0].id || fields[1].id != listed.front().fields[1].id ||
        workflowInputDigest(templateId, fields).isEmpty()) return;

    const auto config = modelConfig();
    HistorySubmission submission{owner_.selected_, QUuid::createUuid().toString(QUuid::WithoutBraces), listed.front().label,
                                 owner_.settings_.provider, config.model, config.endpoint.toString(), {}, "agent", workflowTemplatePreset};
    submission.workspaceId = owner_.selected_.isEmpty() ? owner_.filter_.workspace.value_or(QString{}) : owner_.selectedWorkspaceId_;
    auto operation = std::make_shared<Operation>();
    operation->conversation = submission.conversationId;
    operation->generation = generation_;
    active_.insert(operation->conversation, operation);
    owner_.render();
    owner_.lane_.post([this, operation, submission, templateId, fields](HistoryLane::Storage& db) {
        auto admitted = operation->stop.token().isCancellationRequested() ? std::nullopt : db->startWorkflow(submission, templateId, fields);
        return [this, operation, admitted = std::move(admitted), requestedWorkspace = submission.workspaceId] {
            if (!admitted) { finish(operation, QObject::tr("无法在当前会话启动工作流。")); return; }
            operation->record = std::move(*admitted);
            const auto origin = operation->conversation;
            if (origin != operation->record->admission.conversationId) {
                active_.remove(origin);
                operation->conversation = operation->record->admission.conversationId;
                active_.insert(operation->conversation, operation);
            }
            if (!owner_.stopping_ && owner_.selected_ == origin && !owner_.filter_.archived &&
                (!owner_.filter_.workspace || *owner_.filter_.workspace == requestedWorkspace))
                owner_.load(operation->conversation);
            owner_.publishRunDiagnostic(operation->record->admission);
            if (operation->cancelling) {
                operation->cancelling = false;
                cancelFor(operation->conversation);
                return;
            }
            drive(operation, true);
        };
    }, [this, operation](const QString& error) { finish(operation, error); });
}

bool WorkflowTemplateConnection::startScheduled(HistoryWorkflow record)
{
    const auto& identity = record.request.identity;
    const auto conversation = identity.owner.conversationId;
    if (!owner_.open_ || !record.schedule || conversation.isEmpty() || !conversationIdle(conversation) ||
        !offersSchedule(identity.templateId) || !sameRoute(record) || !scheduleAvailable(record)) return false;

    auto operation = std::make_shared<Operation>();
    operation->conversation = conversation;
    operation->generation = generation_;
    operation->record = std::move(record);
    active_.insert(conversation, operation);
    owner_.publishRunDiagnostic(operation->record->admission);
    if (owner_.selected_ == conversation) owner_.load(conversation);
    else owner_.render();
    drive(operation, true);
    return true;
}

void WorkflowTemplateConnection::pollExpiry()
{
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& operation : active_)
        if (operation->record && operation->record->schedule && operation->record->schedule->expiresAtUtcMs <= now)
            operation->stop.requestCancel();
}

void WorkflowTemplateConnection::interruptSchedule(const QString& conversation, const QString& workspace,
                                                   const QString& scheduleId)
{
    const auto operation = active_.value(conversation);
    if (!operation || !operation->record || !operation->record->schedule) return;
    const auto& record = *operation->record;
    if (record.request.identity.owner.workspaceId == workspace && record.schedule->occurrence.scheduleId == scheduleId)
        operation->stop.requestCancel();
}

void WorkflowTemplateConnection::revokeScheduled(const WorkflowRunIdentity& identity)
{
    const auto operation = active_.value(identity.owner.conversationId);
    if (operation && operation->record && operation->record->schedule &&
        sameWorkflowIdentity(operation->record->request.identity, identity)) {
        operation->stop.requestCancel();
        cancelFor(operation->conversation);
        return;
    }
    if (available()) {
        auto snapshot = std::make_shared<WorkflowRunSnapshot>();
        ++cancellingScheduled_;
        service_->invoke([identity, snapshot](WorkflowTemplatePort& port) { return port.cancel(identity, snapshot); })
            .thenOn(owner_.scheduler_, [this](const pr::Result<void>&) { --cancellingScheduled_; });
    }
}

void WorkflowTemplateConnection::resume(const WorkflowRunIdentity& identity)
{
    const auto* record = find(identity);
    if (!record || !inView(*record) || !canStartHere() || !available() || !sameRoute(*record) || !scheduleAvailable(*record) ||
        !resumable(record->snapshot.status) || inspecting_.contains(inspectionKey(identity))) return;
    auto operation = std::make_shared<Operation>();
    operation->conversation = identity.owner.conversationId;
    operation->generation = generation_;
    operation->record = *record;
    active_.insert(operation->conversation, operation);
    owner_.render();
    resumeFromCheckpoint(operation);
}

void WorkflowTemplateConnection::resumeFromCheckpoint(const OperationPtr& operation)
{
    const auto identity = operation->record->request.identity;
    auto result = std::make_shared<WorkflowRunSnapshot>();
    ++operation->agentCalls;
    service_->invoke([identity, result](WorkflowTemplatePort& port) { return port.inspect(identity, result); })
        .thenOn(owner_.scheduler_, [this, operation, result, identity](const pr::Result<void>& inspected) {
            agentCallSettled(operation);
            if (operation->cancelling || !current(operation)) return;
            if (!canContinue(operation)) { finish(operation); return; }
            if (inspected.hasValue() && sameWorkflowIdentity(result->identity, identity)) {
                if (terminal(result->status)) { update(operation, *result, true, {}, true); return; }
                if (resumable(result->status)) { claim(operation, false); return; }
            }
            if (!inspected.hasValue() && inspected.error().code == pr::ErrorCode::RecoveryFailed) {
                owner_.lane_.post([this, operation, identity](HistoryLane::Storage& db) {
                    const bool unused = !db->workflowHasAttempts(identity);
                    return [this, operation, unused] {
                        if (operation->cancelling || !current(operation)) return;
                        if (unused && canContinue(operation)) claim(operation, true);
                        else finish(operation, QObject::tr("无法核对原工作流检查点。"));
                    };
                }, [this, operation](const QString& error) { finish(operation, error); });
                return;
            }
            finish(operation, QObject::tr("无法恢复原工作流，请确认原 Agent 已启用且检查点可读。"));
        });
}

void WorkflowTemplateConnection::claim(const OperationPtr& operation, bool starting)
{
    const auto identity = operation->record->request.identity;
    const auto route = executionRoute();
    owner_.lane_.post([this, operation, identity, starting, route](HistoryLane::Storage& db) {
        auto record = operation->stop.token().isCancellationRequested() ? std::nullopt :
            db->claimWorkflow(identity, HistoryWorkflowExecution{route, QDateTime::currentMSecsSinceEpoch()});
        return [this, operation, record = std::move(record), starting] {
            if (operation->cancelling || !current(operation)) return;
            if (!record) { finish(operation, QObject::tr("原工作流已经结算或失去当前会话范围。")); return; }
            operation->record = std::move(*record);
            if (!canContinue(operation)) operation->stop.requestCancel();
            drive(operation, starting);
        };
    }, [this, operation](const QString& error) { finish(operation, error); });
}

void WorkflowTemplateConnection::drive(const OperationPtr& operation, bool starting)
{
    if (!canSend(operation)) {
        auto interrupted = operation->record->snapshot;
        stopSnapshot(interrupted, WorkflowStatus::Interrupted);
        update(operation, interrupted, true);
        return;
    }
    auto output = std::make_shared<WorkflowRunSnapshot>();
    const auto request = operation->record->request;
    const auto token = operation->stop.token();
    auto changed = [this, operation](const WorkflowRunSnapshot& state) {
        if (state.status == WorkflowStatus::Running) update(operation, state, false);
    };
    ++operation->agentCalls;
    service_->invoke([request, token, changed, output, starting](WorkflowTemplatePort& port) {
        return starting ? port.start(request, token, changed, output) : port.resume(request, token, changed, output);
    }).thenOn(owner_.scheduler_, [this, operation, output](const pr::Result<void>& result) {
        agentCallSettled(operation);
        if (!current(operation) || operation->cancelling) return;
        if (result.hasValue() && sameWorkflowIdentity(output->identity, operation->record->request.identity) &&
            (terminal(output->status) || output->status == WorkflowStatus::Interrupted)) {
            update(operation, *output, true, output->status == WorkflowStatus::Failed ? workflowFailure() : QString{});
            return;
        }
        auto fallback = operation->record->snapshot;
        const bool interrupted = operation->stop.token().isCancellationRequested() || !available() ||
            (!result.hasValue() && (result.error().code == pr::ErrorCode::ServiceRetiring || result.error().code == pr::ErrorCode::ConfigConflict));
        stopSnapshot(fallback, interrupted ? WorkflowStatus::Interrupted : WorkflowStatus::Failed);
        update(operation, fallback, true, interrupted ? QString{} : workflowFailure());
    });
}

void WorkflowTemplateConnection::update(const OperationPtr& operation, const WorkflowRunSnapshot& state, bool final,
                                        const QString& error, bool inspectedTerminal)
{
    if (!current(operation) || operation->cancelling || !sameWorkflowIdentity(state.identity, operation->record->request.identity)) return;
    const auto route = executionRoute();
    const bool needsGrant = operation->record->schedule &&
        (state.status == WorkflowStatus::Running || state.status == WorkflowStatus::Completed || state.status == WorkflowStatus::Failed);
    const auto token = operation->stop.token();
    owner_.lane_.post([this, operation, state, final, error, inspectedTerminal, route, needsGrant, token](HistoryLane::Storage& db) {
        const bool authorised = !needsGrant || (!token.isCancellationRequested() &&
            db->canExecuteWorkflow(state.identity, {route, QDateTime::currentMSecsSinceEpoch()}));
        const bool stored = authorised && db->saveWorkflowSnapshot(state, inspectedTerminal);
        return [this, operation, state, final, error, stored] {
            if (!current(operation) || operation->cancelling) return;
            if (stored) {
                operation->record->snapshot = state;
                noteSnapshot(state);
                if (const auto outcome = diagnosticOutcome(state.status)) owner_.publishRunDiagnostic(operation->record->admission, outcome);
            }
            if (final) finish(operation, error);
        };
    }, [this, operation, final](const QString& reason) {
        if (final) finish(operation, reason);
        else operation->stop.requestCancel();
    });
}

void WorkflowTemplateConnection::noteSnapshot(const WorkflowRunSnapshot& snapshot)
{
    for (auto& record : records_)
        if (sameWorkflowIdentity(snapshot.identity, record.request.identity)) record.snapshot = snapshot;
    owner_.render();
}

void WorkflowTemplateConnection::cancel(const WorkflowRunIdentity& identity)
{
    const auto* record = find(identity);
    const auto active = active_.value(identity.owner.conversationId);
    if (active && active->record && sameWorkflowIdentity(active->record->request.identity, identity) && inView(*active->record)) {
        cancelFor(identity.owner.conversationId);
        return;
    }
    if (!record || !inView(*record) || !canStartHere() || !resumable(record->snapshot.status)) return;
    auto operation = std::make_shared<Operation>();
    operation->conversation = identity.owner.conversationId;
    operation->generation = generation_;
    operation->record = *record;
    active_.insert(operation->conversation, operation);
    cancelFor(operation->conversation);
}

void WorkflowTemplateConnection::cancelFor(const QString& conversation)
{
    const auto operation = active_.value(conversation);
    if (!operation || operation->cancelling) return;
    operation->cancelling = true;
    owner_.render();
    if (!operation->record) return;
    const auto identity = operation->record->request.identity;
    owner_.lane_.post([this, operation, identity](HistoryLane::Storage& db) {
        const bool cancelled = db->cancelWorkflow(identity);
        return [this, operation, cancelled, identity] {
            if (!current(operation)) return;
            if (cancelled) owner_.publishRunDiagnostic(operation->record->admission, HistoryOutcome::Cancelled);
            if (operation->generation != generation_ || !available()) {
                operation->stop.requestCancel();
                finish(operation);
                return;
            }
            auto output = std::make_shared<WorkflowRunSnapshot>();
            ++operation->agentCalls;
            service_->invoke([identity, output](WorkflowTemplatePort& port) { return port.cancel(identity, output); })
                .thenOn(owner_.scheduler_, [this, operation](const pr::Result<void>&) {
                    agentCallSettled(operation);
                    operation->stop.requestCancel();
                    finish(operation);
                });
        };
    }, [this, operation](const QString& error) {
        operation->stop.requestCancel();
        finish(operation, error);
    });
}

void WorkflowTemplateConnection::reconcile()
{
    if (!available() || !owner_.historyReady_) return;
    for (const auto& record : records_) {
        if (!inView(record) || !resumable(record.snapshot.status) || active_.contains(record.admission.conversationId)) continue;
        const auto identity = record.request.identity;
        const auto key = inspectionKey(identity);
        if (inspected_.contains(key) || inspecting_.contains(key)) continue;
        inspecting_.insert(key);
        inspected_.insert(key);
        const auto generation = generation_;
        auto output = std::make_shared<WorkflowRunSnapshot>();
        service_->invoke([identity, output](WorkflowTemplatePort& port) { return port.inspect(identity, output); })
            .thenOn(owner_.scheduler_, [this, key, identity, generation, output, isScheduled = record.schedule.has_value()](const pr::Result<void>& result) {
                if (generation != generation_ || !result.hasValue() || !sameWorkflowIdentity(output->identity, identity) ||
                    !terminal(output->status) || owner_.stopping_) {
                    inspecting_.remove(key);
                    owner_.render();
                    return;
                }
                const auto route = executionRoute();
                owner_.lane_.post([this, key, output, isScheduled, route](HistoryLane::Storage& db) {
                    const bool requiresGrant = isScheduled &&
                        (output->status == WorkflowStatus::Completed || output->status == WorkflowStatus::Failed);
                    const bool authorised = !requiresGrant ||
                        db->canExecuteWorkflow(output->identity, {route, QDateTime::currentMSecsSinceEpoch()});
                    const auto stored = authorised && db->saveWorkflowSnapshot(*output, true);
                    return [this, key, output, stored] {
                        inspecting_.remove(key);
                        if (stored && !owner_.stopping_ && owner_.selected_ == output->identity.owner.conversationId)
                            owner_.load(output->identity.owner.conversationId);
                        else owner_.render();
                    };
                }, [this, key](const QString&) { inspecting_.remove(key); owner_.render(); });
            });
    }
}

void WorkflowTemplateConnection::finish(const OperationPtr& operation, const QString& error)
{
    if (!current(operation)) return;
    if (operation->agentCalls) {
        operation->finishAfterDrain = error;
        return;
    }
    active_.remove(operation->conversation);
    if (!owner_.stopping_ && owner_.selected_ == operation->conversation) {
        if (!error.isEmpty()) owner_.showError(error);
        owner_.load(operation->conversation);
    } else owner_.render();
}

void WorkflowTemplateConnection::agentCallSettled(const OperationPtr& operation)
{
    --operation->agentCalls;
    if (!operation->agentCalls && operation->finishAfterDrain) finish(operation, *operation->finishAfterDrain);
}

Task WorkflowTemplateConnection::generate(WorkflowStagePrompt prompt, pr::CancellationToken token, std::shared_ptr<QJsonObject> output)
{
    const auto operation = active_.value(prompt.identity.owner.conversationId);
    if (!output || !operation || !canSend(operation) || token.isCancellationRequested() ||
        !sameWorkflowIdentity(prompt.identity, operation->record->request.identity) || prompt.attempt <= 0 ||
        (prompt.stageId != "extract-requirements" && prompt.stageId != "review-coverage") ||
        operation->requestedStages.contains(prompt.stageId)) return pr::failedTask(inactiveStage());

    operation->requestedStages.insert(prompt.stageId);
    auto call = std::make_shared<StageCall>();
    call->prompt = std::move(prompt);
    call->token = std::move(token);
    call->output = std::move(output);
    const auto config = modelConfig();
    const auto route = executionRoute();
    const auto request = operation->record->request;
    owner_.lane_.post([this, operation, call, config, route, request](HistoryLane::Storage& db) {
        const auto extracted = call->prompt.stageId == "review-coverage" ? db->workflowExtraction(call->prompt.identity) : std::nullopt;
        auto wire = workflowStageRequest(config, request, call->prompt, extracted);
        QByteArray digest;
        std::optional<HistoryWorkflowStageAdmission> admission;
        if (wire && !operation->stop.token().isCancellationRequested() && !call->token.isCancellationRequested()) {
            digest = workflowStageDigest(*wire);
            if (!digest.isEmpty()) admission = db->reserveWorkflowStage(call->prompt.identity, call->prompt.stageId,
                call->prompt.attempt, digest, HistoryWorkflowExecution{route, QDateTime::currentMSecsSinceEpoch()});
        }
        return [this, operation, call, wire = std::move(wire), admission = std::move(admission), digest = std::move(digest)]() mutable {
            if (!wire || !admission || !canSend(operation) || call->token.isCancellationRequested()) { call->done.reject(inactiveStage()); return; }
            if (admission->cached) {
                *call->output = std::move(*admission->cached);
                call->done.resolve();
            } else runStage(operation, call, std::move(*wire), digest);
        };
    }, [call](const QString&) { call->done.reject(pr::makeError(pr::ErrorCode::ConfigIo, "Cannot reserve a workflow model stage")); });
    return call->done.task();
}

void WorkflowTemplateConnection::runStage(const OperationPtr& operation, const StageCallPtr& call, ModelRequest request, QByteArray digest)
{
    const auto run = call->prompt.identity.owner.runId;
    auto result = std::make_shared<QJsonObject>();
    owner_.model_->generateWorkflowStage(run, std::move(request), call->token, result)
        .thenOn(owner_.scheduler_, [this, operation, call, result, digest = std::move(digest), run](const pr::Result<void>& reply) {
            const auto usage = owner_.model_->usage(run);
            owner_.model_->release(run);
            if (!canSend(operation) || call->token.isCancellationRequested()) {
                operation->stop.requestCancel();
                call->done.reject(inactiveStage());
                return;
            }
            if (!reply.hasValue()) { call->done.reject(reply.error()); return; }
            const auto route = executionRoute();
            owner_.lane_.post([this, operation, call, result, digest, usage, route](HistoryLane::Storage& db) {
                const bool saved = !operation->stop.token().isCancellationRequested() && !call->token.isCancellationRequested() &&
                    db->finishWorkflowStage(call->prompt.identity, call->prompt.stageId, call->prompt.attempt, digest, *result, usage,
                        HistoryWorkflowExecution{route, QDateTime::currentMSecsSinceEpoch()});
                return [this, operation, call, result, saved] {
                    if (!saved || !canSend(operation) || call->token.isCancellationRequested()) call->done.reject(inactiveStage());
                    else { *call->output = std::move(*result); call->done.resolve(); }
                };
            }, [call](const QString&) { call->done.reject(pr::makeError(pr::ErrorCode::ConfigIo, "Cannot commit a workflow model result")); });
        });
}
}
