#include "user_question_connection.hpp"
#include "session_controller.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;

namespace {

bool waiting(HistoryUserQuestionState state)
{
    return state == HistoryUserQuestionState::Pending || state == HistoryUserQuestionState::Answered;
}

QString stateLabel(HistoryUserQuestionState state)
{
    switch (state) {
    case HistoryUserQuestionState::Pending: return QObject::tr("等待答复");
    case HistoryUserQuestionState::Answered: return QObject::tr("答复已保存");
    case HistoryUserQuestionState::Running: return QObject::tr("正在继续原轮次…");
    case HistoryUserQuestionState::Completed: return QObject::tr("已完成");
    case HistoryUserQuestionState::Cancelled: return QObject::tr("已取消");
    case HistoryUserQuestionState::Failed: return QObject::tr("本轮失败");
    case HistoryUserQuestionState::Interrupted: return QObject::tr("续调中断，答复已保存");
    case HistoryUserQuestionState::Expired: return QObject::tr("此问题已失效");
    }
    return {};
}

ModelRequest frozenModelRequest(const HistoryUserQuestion& record)
{
    const auto endpoint = QUrl(record.endpoint);
    ModelRequest request;
    request.config = {record.provider == "vllm" ? ModelProvider::Vllm : ModelProvider::Replay, record.model, endpoint, false};
    request.approvedEndpoint = endpoint;
    for (const auto entry : record.baseline) {
        const auto message = entry.toObject();
        request.messages.append({message.value("role").toString(), message.value("content").toString(), {}, {}});
    }
    return request;
}

std::optional<QJsonArray> frozenContinuation(const HistoryUserQuestion& record)
{
    QJsonArray result;
    for (const auto& exchange : record.exchanges) {
        if (!exchange.submission) return {};
        const auto reply = ports::userQuestionToolReply(exchange.batch, *exchange.submission);
        if (reply.isEmpty()) return {};
        result.append(QJsonObject{{"role", "assistant"}, {"content", exchange.wire.assistantText},
                                  {"tool_calls", QJsonArray{exchange.wire.toolCall}}});
        result.append(QJsonObject{{"role", "tool"}, {"tool_call_id", exchange.batch.modelCallId},
                                  {"content", QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))}});
    }
    return result;
}

} // namespace

struct UserQuestionConnection::Operation {
    ports::UserQuestionScope scope;
    pr::CancellationSource stop;
    pr::CancellationToken binding;
    pr::CancellationToken initialStop;
    quint64 generation = 0;
    quint64 viewEpoch = 0;
    bool modelAdmitted = false;
    bool cancellingBatch = false;

    bool cancelled() const
    {
        return stop.token().isCancellationRequested() || binding.isCancellationRequested() || initialStop.isCancellationRequested();
    }
};

void UserQuestionConnection::attach(pr::ServiceRef<ports::UserQuestionPort> service, pr::CancellationToken lifetime)
{
    ++generation_;
    service_ = std::move(service);
    lifetime_ = std::move(lifetime);
    owner_.render();
}

void UserQuestionConnection::detach()
{
    ++generation_;
    service_.reset();
    for (const auto& operation : active_)
        if (!operation->cancellingBatch) operation->stop.requestCancel();
    owner_.render();
}

bool UserQuestionConnection::available() const
{
    return service_ && !lifetime_.isCancellationRequested() && !owner_.stopping_;
}

bool UserQuestionConnection::current(quint64 generation) const
{
    return available() && generation_ == generation;
}

QJsonArray UserQuestionConnection::freeze(const QVector<ModelMessage>& previous, const QString& prompt)
{
    QJsonArray snapshot;
    for (const auto& message : previous)
        if ((message.role == "user" || message.role == "assistant") && !message.content.isEmpty() &&
            message.toolCallId.isEmpty() && message.toolCalls.isEmpty())
            snapshot.append(QJsonObject{{"role", message.role}, {"content", message.content}});
    snapshot.append(QJsonObject{{"role", "user"}, {"content", prompt}});
    return snapshot;
}

const HistoryUserQuestion* UserQuestionConnection::currentRecord() const
{
    for (const auto& record : records_)
        if (record.scope.conversationId == owner_.selected_ && !record.exchanges.isEmpty()) return &record;
    return nullptr;
}

bool UserQuestionConnection::waitingFor(const QString& conversation) const
{
    for (const auto& record : records_)
        if (record.scope.conversationId == conversation && waiting(record.state)) return true;
    return false;
}

bool UserQuestionConnection::inCurrentScope(const HistoryUserQuestion& record) const
{
    return owner_.open_ && owner_.historyReady_ && !owner_.stopping_ && !owner_.filter_.archived &&
        owner_.selected_ == record.scope.conversationId && owner_.selectedWorkspaceId_ == record.scope.workspaceId;
}

bool UserQuestionConnection::routeMatches(const HistoryUserQuestion& record) const
{
    const auto& settings = owner_.settings_;
    if (record.provider != settings.provider || record.model != settings.model) return false;
    if (record.provider == "replay") return record.endpoint == "local:replay";
    return record.provider == "vllm" && record.endpoint == settings.endpoint;
}

bool UserQuestionConnection::canAct(const HistoryUserQuestion& record) const
{
    const auto& conversation = record.scope.conversationId;
    return waiting(record.state) && inCurrentScope(record) && !busyFor(conversation) &&
        !owner_.runs_.contains(conversation) && !owner_.admitting_.contains(conversation) &&
        !owner_.goalAgent_.busyFor(conversation) && !owner_.planReviews_.busyFor(conversation) &&
        !owner_.schedules_.busyFor(conversation) && !owner_.workflows_.busyFor(conversation);
}

void UserQuestionConnection::render()
{
    if (!owner_.page_) return;
    const auto* selected = owner_.historyReady_ ? currentRecord() : nullptr;
    if (!selected) {
        owner_.page_->setUserQuestion({});
        return;
    }

    auto viewFor = [](const HistoryUserQuestionExchange& exchange, QString status) {
        return ui::UserQuestionView{exchange.batch, ports::userQuestionDigest(exchange.batch), exchange.submission,
                                    false, false, std::move(status)};
    };
    auto currentView = viewFor(selected->exchanges.back(), stateLabel(selected->state));
    currentView.canCancel = canAct(*selected);
    currentView.canAnswer = currentView.canCancel && available() && routeMatches(*selected);
    if (busyFor(selected->scope.conversationId)) currentView.status = QObject::tr("正在处理答复…");
    else if (currentView.canCancel && !available()) currentView.status = QObject::tr("询问服务暂不可用，原问题已保留");
    else if (currentView.canCancel && !routeMatches(*selected))
        currentView.status = QObject::tr("切回本轮模型后可答复（%1）").arg(selected->model);

    QVector<ui::UserQuestionView> earlier;
    for (const auto& record : records_) {
        if (record.scope.conversationId != selected->scope.conversationId) continue;
        for (int i = record.exchanges.size() - 1; i >= 0; --i) {
            if (&record == selected && i == record.exchanges.size() - 1) continue;
            const auto& exchange = record.exchanges.at(i);
            earlier.append(viewFor(exchange, exchange.submission ? QObject::tr("已答复") : stateLabel(record.state)));
        }
    }
    owner_.page_->setUserQuestion(std::move(currentView), std::move(earlier));
}

void UserQuestionConnection::start(HistoryUserQuestion record, quint64 generation, pr::CancellationToken stop)
{
    auto operation = std::make_shared<Operation>();
    operation->scope = record.scope;
    operation->binding = lifetime_;
    operation->initialStop = std::move(stop);
    operation->generation = generation;
    active_.insert(record.scope.conversationId, operation);
    owner_.render();
    drive(operation, std::move(record), true);
}

void UserQuestionConnection::submit(const QString& runId, const ports::UserQuestionSubmission& submission)
{
    const auto* selected = currentRecord();
    if (!selected || selected->scope.runId != runId || !canAct(*selected) || !available() || !routeMatches(*selected)) return;
    const auto& exchange = selected->exchanges.back();
    if (ports::userQuestionSubmissionDigest(exchange.batch, submission).isEmpty()) return;

    auto operation = std::make_shared<Operation>();
    operation->scope = selected->scope;
    operation->binding = lifetime_;
    operation->generation = generation_;
    operation->viewEpoch = owner_.refresh_;
    active_.insert(operation->scope.conversationId, operation);
    owner_.render();
    owner_.lane_.post([this, operation, submission](HistoryLane::Storage& db) {
        const auto record = operation->cancelled() ? std::nullopt : db->answerUserQuestion(operation->scope, submission);
        return [this, operation, record, digest = submission.batchSha256] {
            if (!record || operation->cancelled() || !current(operation->generation) ||
                operation->viewEpoch != owner_.refresh_ || !inCurrentScope(*record) || !routeMatches(*record)) {
                release(operation);
                return;
            }
            owner_.lane_.post([this, operation, digest](HistoryLane::Storage& db) {
                auto claimed = operation->cancelled() ? std::nullopt : db->claimUserQuestion(operation->scope, digest);
                return [this, operation, claimed = std::move(claimed)]() mutable {
                    if (!claimed) { release(operation); return; }
                    drive(operation, std::move(*claimed), false);
                };
            }, [this, operation](const QString& error) { release(operation, error); });
        };
    }, [this, operation](const QString& error) { release(operation, error); });
}

void UserQuestionConnection::drive(const std::shared_ptr<Operation>& operation, HistoryUserQuestion record, bool initial)
{
    if (!current(operation->generation) || operation->cancelled() || !routeMatches(record) ||
        (!initial && (operation->viewEpoch != owner_.refresh_ || !inCurrentScope(record)))) {
        operation->stop.requestCancel();
        finish(operation, record, nullptr);
        return;
    }
    auto continuation = frozenContinuation(record);
    if (!continuation || (initial && !record.exchanges.isEmpty()) || (!initial && record.exchanges.isEmpty()) || record.baseline.isEmpty() ||
        !owner_.model_->admitUserQuestion(record.scope, frozenModelRequest(record), std::move(*continuation), operation->stop.token())) {
        finish(operation, record, nullptr, QObject::tr("无法恢复获准的模型请求。"));
        return;
    }
    operation->modelAdmitted = true;
    auto output = std::make_shared<ports::UserQuestionResult>();
    const auto token = operation->stop.token();
    auto request = service_->invoke([operation, record, initial, output, token](ports::UserQuestionPort& port) {
        if (operation->cancelled())
            return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "User question binding retired"));
        if (initial)
            return port.start({record.scope, record.baseline.last().toObject().value("content").toString()}, token, output);
        const auto& exchange = record.exchanges.back();
        return port.resume(exchange.batch, *exchange.submission, token, output);
    });
    request.thenOn(owner_.scheduler_, [this, operation, record = std::move(record), output](const pr::Result<void>& result) {
        if (!result.hasValue() && result.error().code == pr::ErrorCode::OperationCancelled) operation->stop.requestCancel();
        finish(operation, record, result.hasValue() ? output.get() : nullptr,
               result.hasValue() ? QString{} : QString::fromStdString(result.error().message));
    });
}

void UserQuestionConnection::finish(const std::shared_ptr<Operation>& operation, const HistoryUserQuestion& record,
                                    const ports::UserQuestionResult* result, const QString& error)
{
    const auto& runId = operation->scope.runId;
    auto outcome = operation->cancelled() ? HistoryOutcome::Cancelled : HistoryOutcome::Failed;
    auto text = error;
    std::optional<ports::UserQuestionBatch> batch;
    std::optional<HistoryUserQuestionWire> wire;
    if (result && outcome != HistoryOutcome::Cancelled) {
        if (const auto* draft = std::get_if<ports::UserQuestionBatch>(result)) {
            if (ports::sameUserQuestionScope(draft->scope, operation->scope) && draft->sequence == record.exchanges.size() + 1)
                wire = owner_.model_->userQuestionWire(runId, *draft);
            if (wire) batch = *draft;
        } else if (const auto* answer = std::get_if<QString>(result);
                   answer && owner_.model_->matchesUserQuestionAnswer(runId, *answer)) {
            outcome = HistoryOutcome::Completed;
            text = *answer;
        }
    }
    if (!batch && outcome == HistoryOutcome::Failed && text.isEmpty()) text = QObject::tr("提问结果未通过本轮核验。");
    const auto usage = operation->modelAdmitted ? owner_.model_->usage(runId) : ModelUsage{};
    if (operation->modelAdmitted) owner_.model_->release(runId);
    owner_.lane_.post([this, operation, admission = record.admission, batch, wire, usage, outcome, text](HistoryLane::Storage& db) {
        if (batch && !operation->cancelled() && db->saveUserQuestionBatch(operation->scope, *batch, *wire, usage))
            return HistoryLane::Delivered{[this, operation] { release(operation); }};

        const auto terminal = operation->cancelled() ? HistoryOutcome::Cancelled : outcome;
        const auto message = terminal == HistoryOutcome::Cancelled ? QObject::tr("已停止") :
            batch ? QObject::tr("问题已失去当前会话范围。") : text;
        const bool stored = db->finishUserQuestion(operation->scope, terminal, message, usage);
        return HistoryLane::Delivered{[this, operation, admission, terminal, stored, message] {
            if (stored) owner_.publishRunDiagnostic(admission, terminal);
            release(operation, stored && terminal == HistoryOutcome::Failed ? message : QString{});
        }};
    }, [this, operation](const QString& reason) { release(operation, reason); });
}

void UserQuestionConnection::cancel(const QString& runId, const QByteArray& digest)
{
    const auto* selected = currentRecord();
    if (!selected || selected->scope.runId != runId || !canAct(*selected)) return;
    const auto batch = selected->exchanges.back().batch;
    const auto admission = selected->admission;
    if (digest.isEmpty() || digest != ports::userQuestionDigest(batch)) return;

    auto operation = std::make_shared<Operation>();
    operation->scope = selected->scope;
    operation->cancellingBatch = true;
    operation->generation = generation_;
    active_.insert(operation->scope.conversationId, operation);
    owner_.render();
    owner_.lane_.post([this, operation, batch, digest, admission](HistoryLane::Storage& db) {
        const bool cancelled = db->cancelUserQuestion(operation->scope, digest);
        return [this, operation, admission, batch, cancelled] {
            if (!cancelled) { release(operation); return; }
            owner_.publishRunDiagnostic(admission, HistoryOutcome::Cancelled);
            if (!current(operation->generation)) { release(operation); return; }
            const auto token = operation->stop.token();
            service_->invoke([batch, token, binding = lifetime_](ports::UserQuestionPort& port) {
                if (binding.isCancellationRequested())
                    return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "User question binding retired"));
                return port.cancel(batch, token);
            }).thenOn(owner_.scheduler_, [this, operation](const pr::Result<void>&) { release(operation); });
        };
    }, [this, operation](const QString& error) { release(operation, error); });
}

void UserQuestionConnection::stopFor(const QString& conversation)
{
    const auto operation = active_.value(conversation);
    if (operation) operation->stop.requestCancel();
}

void UserQuestionConnection::stopForWorkspace(const QString& workspace)
{
    for (const auto& operation : active_)
        if (operation->scope.workspaceId == workspace) operation->stop.requestCancel();
}

void UserQuestionConnection::release(const std::shared_ptr<Operation>& operation, const QString& error)
{
    const auto& conversation = operation->scope.conversationId;
    if (active_.value(conversation) != operation) return;
    active_.remove(conversation);
    if (!owner_.stopping_ && owner_.selected_ == conversation) {
        if (!error.isEmpty()) owner_.showError(error);
        owner_.load(conversation);
    } else owner_.render();
}

} // namespace loom_ai
