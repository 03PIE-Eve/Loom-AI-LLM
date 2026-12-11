#include "team_text_connection.hpp"
#include "session_controller.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;
using namespace ports;

namespace {

pr::ErrorInfo cancelled()
{
    return pr::makeError(pr::ErrorCode::OperationCancelled, "Team text call was cancelled");
}

pr::ErrorInfo refused()
{
    return pr::makeError(pr::ErrorCode::ConfigConflict, "Team text role has no current grant");
}

pr::ErrorInfo historyFailure()
{
    return pr::makeError(pr::ErrorCode::ConfigIo, "Team text history could not save the role");
}

TeamTextRoleError roleError(pr::ErrorCode code)
{
    switch (code) {
    case pr::ErrorCode::InvalidArgument:
    case pr::ErrorCode::ConfigConflict: return TeamTextRoleError::Refused;
    case pr::ErrorCode::DependencyMissing:
    case pr::ErrorCode::ServiceRetiring:
    case pr::ErrorCode::SchedulerClosed: return TeamTextRoleError::Unavailable;
    case pr::ErrorCode::AbiProtocol: return TeamTextRoleError::InvalidReply;
    default: return TeamTextRoleError::ModelFailed;
    }
}

} // namespace

struct TeamTextConnection::Operation {
    QString conversation, workspace;
    QString input;
    ModelConfig config;
    HistoryAdmission admission;
    TeamTextIdentity identity;
    pr::CancellationSource stop;
    std::optional<HistoryTeamStop> stopReason;
    int roleCalls = 0;
    bool agentSettled = false;
    bool finishQueued = false;
    std::optional<TeamTextResult> result;
    QString error;
};

struct TeamTextConnection::Call {
    TeamTextModelRequest request;
    pr::CancellationToken caller;
    std::shared_ptr<TeamTextModelReply> output;
    std::shared_ptr<TeamTextModelReply> verified = std::make_shared<TeamTextModelReply>();
    std::shared_ptr<ModelUsage> usage = std::make_shared<ModelUsage>();
    pr::Promise<void> done;
};

void TeamTextConnection::attach(pr::ServiceRef<TeamTextPort> service, pr::CancellationToken token)
{
    interrupt();
    service_ = std::move(service);
    binding_ = std::move(token);
    definition_.reset();
    const auto read = service_->withService([this](TeamTextPort& port) { definition_ = port.definition(); });
    if (!read.hasValue() || (definition_ && !validTeamTextDefinition(*definition_))) definition_.reset();
    owner_.render();
}

void TeamTextConnection::detach()
{
    interrupt();
    service_.reset();
    definition_.reset();
    owner_.render();
}

bool TeamTextConnection::available() const
{
    return service_ && definition_ && !binding_.isCancellationRequested() && !owner_.stopping_;
}

bool TeamTextConnection::canSend(const OperationPtr& operation) const
{
    return available() && owner_.open_ && !owner_.lifetime_.isCancellationRequested() && !operation->agentSettled &&
        !operation->stop.token().isCancellationRequested() && active_.value(operation->conversation) == operation;
}

bool TeamTextConnection::cancelling(const QString& conversation) const
{
    const auto operation = active_.value(conversation);
    return operation && operation->stop.token().isCancellationRequested();
}

void TeamTextConnection::cancelFor(const QString& conversation)
{
    if (const auto operation = active_.value(conversation)) requestStop(operation, HistoryTeamStop::Cancelled);
}

void TeamTextConnection::interrupt(const QString& conversation, const QString& workspace)
{
    for (const auto& operation : active_) {
        if ((conversation.isEmpty() && workspace.isEmpty()) ||
            (!conversation.isEmpty() && operation->conversation == conversation) ||
            (!workspace.isEmpty() && operation->workspace == workspace)) requestStop(operation, HistoryTeamStop::Interrupted);
    }
}

void TeamTextConnection::requestStop(const OperationPtr& operation, HistoryTeamStop reason)
{
    if (operation->stopReason || operation->finishQueued) return;
    operation->stopReason = reason;
    operation->stop.requestCancel();
    recordStop(operation);
}

void TeamTextConnection::recordStop(const OperationPtr& operation)
{
    if (!operation->stopReason || operation->admission.runId.isEmpty()) return;
    const auto identity = operation->identity;
    const auto reason = *operation->stopReason;
    owner_.lane_.post([identity, reason](HistoryLane::Storage& db) {
        if (db) db->requestTeamTextStop(identity, reason);
        return HistoryLane::Delivered{};
    }, [operation](const QString& error) { operation->error = error; });
}

void TeamTextConnection::start(const QString& text, const QString& submissionId)
{
    const auto origin = owner_.selected_;
    const auto view = owner_.page_;
    const auto reject = [view, origin, submissionId] { if (view) view->rejectSend(origin, submissionId); };
    const auto& settings = owner_.settings_;
    const bool vllm = settings.provider == "vllm";
    const ModelConfig config{vllm ? ModelProvider::Vllm : ModelProvider::Replay, settings.model,
        QUrl(vllm ? settings.endpoint : QStringLiteral("local:replay"))};
    if (!available() || !owner_.historyReady_ || owner_.filter_.archived || config.model.trimmed().isEmpty() ||
        (!vllm && settings.provider != "replay") ||
        (vllm && !isLocalModelEndpoint(config.endpoint)) || teamTextInputDigest(text).isEmpty()) {
        reject();
        owner_.showError(QObject::tr("当前会话无法并行审阅与摘要。请检查 Agent 和模型设置。"));
        return;
    }

    auto operation = std::make_shared<Operation>();
    operation->conversation = origin;
    operation->workspace = origin.isEmpty() ? owner_.filter_.workspace.value_or(QString{}) : owner_.selectedWorkspaceId_;
    operation->input = text;
    operation->config = config;
    const auto filter = owner_.filter_.workspace;
    const auto token = definition_->summarySkillToken;
    const auto provider = settings.provider;
    active_.insert(origin, operation);
    owner_.lastError_.clear();
    owner_.render();
    owner_.lane_.post([this, operation, origin, filter, view, reject, token, provider, submissionId](HistoryLane::Storage& db) {
        TeamTextIdentity identity;
        HistoryAdmission admission;
        if (db && !operation->stop.token().isCancellationRequested()) {
            const auto& config = operation->config;
            admission = db->submitTeamText(origin, submissionId, operation->input, token, provider, config.model,
                config.endpoint.toString(QUrl::FullyEncoded), &identity, operation->workspace);
        }
        return [this, operation, origin, filter, view, reject, submissionId, admission, identity] {
            if (admission.runId.isEmpty() || (!admission.replayed && !validTeamTextIdentity(identity))) {
                reject();
                clear(operation, operation->stop.token().isCancellationRequested() ? QString{} :
                    QObject::tr("无法在原会话中保存这次审阅与摘要。"));
                return;
            }
            if (view) view->acceptSend(origin, submissionId, admission.conversationId);
            const bool follow = !owner_.stopping_ && owner_.selected_ == origin && owner_.filter_.workspace == filter &&
                !owner_.filter_.archived;
            if (admission.replayed) {
                clear(operation);
                if (follow && origin != admission.conversationId) owner_.load(admission.conversationId);
                return;
            }
            operation->identity = identity;
            operation->admission = admission;
            recordStop(operation);
            if (operation->conversation != admission.conversationId) {
                active_.remove(operation->conversation);
                operation->conversation = admission.conversationId;
                active_.insert(operation->conversation, operation);
            }
            owner_.publishRunDiagnostic(admission);
            if (!owner_.stopping_) owner_.load(follow ? operation->conversation : owner_.selected_);
            submitToAgent(operation);
        };
    }, [this, operation, reject](const QString& error) { reject(); clear(operation, error); });
}

void TeamTextConnection::submitToAgent(const OperationPtr& operation)
{
    if (!canSend(operation)) {
        requestStop(operation, HistoryTeamStop::Interrupted);
        operation->agentSettled = true;
        finish(operation);
        return;
    }
    const auto identity = operation->identity;
    const auto stop = operation->stop.token();
    const auto binding = binding_;
    auto output = std::make_shared<TeamTextResult>();
    service_->invoke([identity, stop, binding, output](TeamTextPort& port) {
        if (stop.isCancellationRequested() || binding.isCancellationRequested()) return pr::failedTask(cancelled());
        return port.start(identity, stop, output);
    }).thenOn(owner_.scheduler_, [this, operation, output](const pr::Result<void>& result) {
        operation->agentSettled = true;
        if (operation->roleCalls || !available() || owner_.lifetime_.isCancellationRequested())
            requestStop(operation, HistoryTeamStop::Interrupted);
        if (result.hasValue() && validTeamTextResult(operation->identity, *output)) operation->result = std::move(*output);
        else if (!operation->stopReason)
            operation->error = QObject::tr("并行审阅与摘要未能完成。");
        finish(operation);
    });
}

void TeamTextConnection::finish(const OperationPtr& operation)
{
    if (!operation->agentSettled || operation->roleCalls || operation->finishQueued) return;
    operation->finishQueued = true;
    const auto identity = operation->identity;
    const auto reason = operation->stopReason;
    auto result = std::move(operation->result);
    owner_.lane_.post([this, operation, identity, reason, result = std::move(result)](HistoryLane::Storage& db) {
        if (db && reason) db->requestTeamTextStop(identity, *reason);
        bool saved = db && !reason && result && db->finishTeamText(identity, *result);
        if (!saved && db) saved = db->interruptTeamText(identity);
        return [this, operation, saved] {
            clear(operation, saved ? operation->error : QObject::tr("无法保存审阅与摘要的结果。"));
        };
    }, [this, operation](const QString& error) { clear(operation, error); });
}

void TeamTextConnection::clear(const OperationPtr& operation, const QString& error)
{
    const auto& conversation = operation->conversation;
    if (active_.value(conversation) != operation) return;
    active_.remove(conversation);
    if (owner_.stopping_) return;
    if (owner_.selected_ == conversation && !error.isEmpty()) owner_.showError(error);
    owner_.load(owner_.selected_);
}

Task TeamTextConnection::generate(TeamTextModelRequest request, pr::CancellationToken caller,
                                  std::shared_ptr<TeamTextModelReply> output)
{
    if (!output || !validTeamTextModelRequest(request))
        return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Invalid team text model request"));
    const auto& identity = request.child.parent;
    const auto operation = active_.value(identity.owner.conversationId);
    if (!operation || !sameTeamTextIdentity(identity, operation->identity)) return pr::failedTask(refused());
    if (!canSend(operation) || caller.isCancellationRequested()) return pr::failedTask(cancelled());

    auto call = std::make_shared<Call>();
    call->request = std::move(request);
    call->caller = std::move(caller);
    call->output = std::move(output);
    ++operation->roleCalls;
    owner_.lane_.post([this, operation, call](HistoryLane::Storage& db) {
        const bool stopped = operation->stop.token().isCancellationRequested() || call->caller.isCancellationRequested();
        const bool claimed = !stopped && db && db->claimTeamTextRole(call->request.child);
        return [this, operation, call, claimed, stopped] {
            if (!claimed) completeCall(operation, call, stopped ? cancelled() : refused());
            else if (!canSend(operation) || call->caller.isCancellationRequested()) settleModel(operation, call, cancelled());
            else runModel(operation, call);
        };
    }, [this, operation, call](const QString&) { completeCall(operation, call, historyFailure()); });
    return call->done.task();
}

void TeamTextConnection::runModel(const OperationPtr& operation, const CallPtr& call)
{
    const auto current = [this, operation, caller = call->caller] {
        return canSend(operation) && !caller.isCancellationRequested();
    };
    owner_.model_->generateTeamTextRole(call->request, operation->input, operation->config, call->caller, call->verified,
        call->usage, current, operation->stop.token()).thenOn(owner_.scheduler_, [this, operation, call](const pr::Result<void>& result) {
            if (!result.hasValue()) settleModel(operation, call, result.error());
            else if (!validTeamTextModelReply(call->request.child, *call->verified))
                settleModel(operation, call, pr::makeError(pr::ErrorCode::AbiProtocol, "Invalid team text model reply"));
            else settleModel(operation, call, {});
        });
}

void TeamTextConnection::settleModel(const OperationPtr& operation, const CallPtr& call, std::optional<pr::ErrorInfo> error)
{
    if (!canSend(operation)) {
        requestStop(operation, HistoryTeamStop::Interrupted);
        completeCall(operation, call, cancelled());
        return;
    }
    if (call->caller.isCancellationRequested()) error = cancelled();
    TeamTextRoleResult role{call->request.child, TeamTextRoleStatus::Completed, TeamTextRoleError::None, call->verified->text};
    if (error) {
        const bool stopped = error->code == pr::ErrorCode::OperationCancelled;
        role = {role.child, stopped ? TeamTextRoleStatus::Cancelled : TeamTextRoleStatus::Failed,
            stopped ? TeamTextRoleError::None : roleError(error->code), {}};
    }
    const auto usage = error ? ModelUsage{} : *call->usage;
    owner_.lane_.post([this, operation, call, role = std::move(role), usage, error = std::move(error)](HistoryLane::Storage& db) {
        const bool saved = db && db->settleTeamTextRole(role, usage);
        return [this, operation, call, error, saved] {
            completeCall(operation, call, saved ? error : std::optional<pr::ErrorInfo>(historyFailure()));
        };
    }, [this, operation, call](const QString&) { completeCall(operation, call, historyFailure()); });
}

void TeamTextConnection::completeCall(const OperationPtr& operation, const CallPtr& call, std::optional<pr::ErrorInfo> error)
{
    --operation->roleCalls;
    if (error) call->done.reject(*error);
    else {
        *call->output = std::move(*call->verified);
        call->done.resolve();
    }
    finish(operation);
}

} // namespace loom_ai
