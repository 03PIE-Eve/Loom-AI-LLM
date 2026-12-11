#include "goal_connection.hpp"
#include "session_controller.hpp"
#include <stdexcept>

namespace loom_ai {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;

namespace {
bool sameRoute(const ui::ModelSettings& lhs, const ui::ModelSettings& rhs)
{
    return lhs.provider == rhs.provider && lhs.model == rhs.model && lhs.endpoint == rhs.endpoint;
}

bool validRoute(const ui::ModelSettings& settings)
{
    return settings.provider == "vllm" && !settings.model.isEmpty() && isLocalModelEndpoint(QUrl(settings.endpoint));
}

QString detail(const QString& key)
{
    if (key == "interrupted") return QObject::tr("上次执行已中断，可以恢复。");
    if (key == "round_limit") return QObject::tr("已达到工作轮数上限。");
    if (key == "model_blocked") return QObject::tr("模型报告目标受阻。");
    if (key == "model_failed") return QObject::tr("上一轮执行失败，可以恢复。");
    if (key == "model_paused") return QObject::tr("模型提议暂停，已保存本轮报告。");
    if (key == "scope_changed") return QObject::tr("工作区已变更，请重新确认后继续。");
    if (key == "completed") return QObject::tr("目标已完成。");
    if (key == "running" || key == "pending") return QObject::tr("正在执行目标。");
    if (key == "paused") return QObject::tr("目标已暂停。");
    return {};
}

auto inactiveControl()
{
    return pr::makeError(pr::ErrorCode::OperationCancelled, "Goal control authorization is no longer active");
}

void requireWorkspace(HistoryStore& history, const QString& conversation, const QString& workspace)
{
    const auto record = history.conversation(conversation);
    if (!record || record->workspaceId != workspace)
        throw std::runtime_error("The conversation workspace changed before the goal was authorized.");
}
}

struct GoalConnection::Flight {
    QString conversation, goalId, workspace;
    quint64 revision = 0;
    Settings route;
    bool modelControl = false;
    std::optional<ports::GoalControlScope> scope;
    pr::CancellationSource stop;
};

GoalConnection::GoalConnection(SessionController& owner)
    : owner_(owner), scheduler_(std::make_shared<pr::qt::QtScheduler>(this)) {}

void GoalConnection::bind(ui::WorkbenchView& view)
{
    if (view_) disconnect(view_, nullptr, this, nullptr);
    view_ = &view;
    connect(&view, &ui::WorkbenchView::goalRequested, this, &GoalConnection::request);
    connect(&view, &QObject::destroyed, this, [this] { revoke(owner_.selected_); });
}

void GoalConnection::attach(pr::ServiceRef<ports::GoalRoundPort> service, pr::CancellationToken lifetime)
{
    detach();
    service_ = std::move(service);
    lifetime_ = lifetime;
    owner_.render();
}

void GoalConnection::detach()
{
    service_.reset();
    if (flight_ && !flight_->modelControl) revoke(flight_->conversation);
    owner_.render();
}

void GoalConnection::attach(pr::ServiceRef<ports::GoalControlRoundPort> service, pr::CancellationToken lifetime)
{
    detachControl();
    controlService_ = std::move(service);
    controlLifetime_ = lifetime;
    owner_.render();
}

void GoalConnection::detachControl()
{
    controlService_.reset();
    if (flight_ && flight_->modelControl) revoke(flight_->conversation);
    owner_.render();
}

bool GoalConnection::available(bool modelControl) const
{
    return modelControl ? controlService_ && !controlLifetime_.isCancellationRequested() :
                          service_ && !lifetime_.isCancellationRequested();
}

void GoalConnection::poll()
{
    if (controlService_ && !available(true)) detachControl();
    if (service_ && !available(false)) detach();
}

bool GoalConnection::busy() const { return flight_ || mutations_ || controlCalls_; }
bool GoalConnection::busyFor(const QString& conversation) const { return flight_ && flight_->conversation == conversation; }

void GoalConnection::selectRecord(std::optional<HistoryGoal> goal) { record_ = std::move(goal); }

void GoalConnection::render()
{
    if (!owner_.page_) return;
    const bool active = busyFor(owner_.selected_);
    const bool visible = owner_.open_ && !owner_.stopping_ && (available() || record_ || active);
    const bool idle = !owner_.runs_.contains(owner_.selected_) && !owner_.admitting_.contains(owner_.selected_) &&
                      !owner_.schedules_.busyFor(owner_.selected_) && !owner_.planReviews_.busyFor(owner_.selected_) &&
                      !owner_.userQuestions_.busyFor(owner_.selected_) && !owner_.userQuestions_.waitingFor(owner_.selected_) &&
                      !owner_.workflowBusyFor(owner_.selected_) &&
                      !owner_.summaries_.busy();
    const bool ready = visible && owner_.historyReady_ && !owner_.filter_.archived && !mutations_;
    const bool canRun = ready && idle && !flight_ && available() && validRoute(owner_.settings_);
    ui::GoalPanelState state;
    state.visible = visible;
    state.canOpen = visible && (owner_.historyReady_ || active);
    state.model = owner_.settings_.model;
    state.endpoint = owner_.settings_.endpoint;
    state.modelControl = available(true);
    state.workspaceId = owner_.selected_.isEmpty() ? owner_.filter_.workspace.value_or(QString{}) : owner_.selectedWorkspaceId_;
    state.maySave = canRun;
    if (record_) {
        state.goalId = record_->id;
        state.revision = record_->revision;
        state.objective = record_->objective;
        state.admittedRounds = record_->admittedRounds;
        state.roundLimit = record_->roundLimit;
        state.status = detail(record_->statusDetail);
        if (record_->statusDetail == "model_paused" && record_->admittedRounds >= record_->roundLimit)
            state.status += tr(" 已达到工作轮数上限。");
        state.mayResume = canRun && record_->admittedRounds < record_->roundLimit &&
            record_->status != HistoryGoalStatus::Completed && record_->status != HistoryGoalStatus::Running;
        state.mayClear = ready && !active;
    }
    if (active) {
        const bool stopped = flight_->stop.token().isCancellationRequested();
        state.goalId = flight_->goalId;
        state.revision = flight_->revision;
        state.status = stopped ? tr("正在暂停目标") : tr("正在执行目标");
        state.mayPause = !stopped;
    } else if (!available()) {
        state.status = state.status.isEmpty() ? tr("需要支持目标执行的 Agent") :
            tr("%1 启用支持目标执行的 Agent 后可运行。").arg(state.status);
    } else if (!validRoute(owner_.settings_)) {
        state.status = state.status.isEmpty() ? tr("请选择本机 vLLM 模型。") :
            tr("%1 选择本机 vLLM 模型后可运行。").arg(state.status);
    }
    owner_.page_->setGoalState(std::move(state));
}

void GoalConnection::request(const QString& conversation, const QString& goalId, quint64 revision, ui::GoalAction action,
                             const QString& objective, int limit, const Settings& settings, bool modelControl, const QString& workspaceId)
{
    if (!owner_.open_ || owner_.stopping_ || owner_.selected_ != conversation) return;
    if (workspaceId != (conversation.isEmpty() ? owner_.filter_.workspace.value_or(QString{}) : owner_.selectedWorkspaceId_)) return;
    if (action == ui::GoalAction::Pause) {
        if (busyFor(conversation) && flight_->goalId == goalId && flight_->revision == revision) revoke(conversation);
        return;
    }
    if (!owner_.historyReady_ || owner_.filter_.archived || mutations_ ||
        (record_ ? record_->id != goalId || record_->revision != revision : !goalId.isEmpty())) return;
    if (action == ui::GoalAction::Clear && record_ && !busyFor(conversation)) {
        const auto previous = *record_;
        mutate(conversation, [previous, workspaceId](HistoryStore& db) {
            requireWorkspace(db, previous.conversationId, workspaceId);
            if (!db.clearGoal(previous)) throw std::runtime_error("The goal changed before it could be cleared.");
        });
        return;
    }
    if (!available(modelControl) || modelControl != available(true) || flight_ ||
        owner_.runs_.contains(conversation) || owner_.admitting_.contains(conversation) ||
        owner_.schedules_.busyFor(conversation) || owner_.planReviews_.busyFor(conversation) || owner_.summaries_.busy() ||
        owner_.userQuestions_.busyFor(conversation) || owner_.userQuestions_.waitingFor(conversation) || owner_.workflowBusyFor(conversation) ||
        !sameRoute(owner_.settings_, settings) || !validRoute(settings)) return;
    if (action == ui::GoalAction::Resume && !record_) return;
    if (action == ui::GoalAction::SaveAndRun &&
        (objective.isEmpty() || objective.size() > 8192 || limit < 1 || limit > ports::maxGoalRounds)) return;
    if (action != ui::GoalAction::SaveAndRun && action != ui::GoalAction::Resume) return;

    const auto flight = std::make_shared<Flight>();
    flight->conversation = conversation;
    flight->route = settings;
    flight->modelControl = modelControl;
    flight->workspace = workspaceId;
    flight_ = flight;
    if (action == ui::GoalAction::Resume) {
        flight->goalId = record_->id;
        flight->revision = record_->revision;
        advance(flight, *record_, record_->status != HistoryGoalStatus::Ready);
    } else {
        owner_.lane_.post([this, flight, conversation, previous = record_, objective, limit, workspaceId](HistoryLane::Storage& db) {
            if (flight->stop.token().isCancellationRequested()) return HistoryLane::Delivered([this, flight] { release(flight); });
            if (!conversation.isEmpty()) requireWorkspace(*db, conversation, workspaceId);
            const auto saved = previous ? db->editGoal(*previous, objective, limit) :
                               db->createGoal(conversation, objective, limit, workspaceId);
            return HistoryLane::Delivered([this, flight, saved] {
                if (!canAdvance(flight)) { release(flight); return; }
                flight->goalId = saved.id;
                flight->revision = saved.revision;
                flight->conversation = saved.conversationId;
                owner_.load(saved.conversationId);
                advance(flight, saved, true);
            });
        }, [this, flight](const QString& error) { owner_.showError(error); release(flight); });
    }
    owner_.render();
}

bool GoalConnection::canAdvance(const std::shared_ptr<Flight>& flight) const
{
    return flight_ == flight && available(flight->modelControl) && !owner_.stopping_ && owner_.open_ &&
        !owner_.filter_.archived && owner_.selected_ == flight->conversation &&
        sameRoute(owner_.settings_, flight->route) && !flight->stop.token().isCancellationRequested();
}

bool GoalConnection::controlCurrent(const ports::GoalControlScope& scope) const
{
    return flight_ && flight_->scope && ports::sameGoalControlScope(*flight_->scope, scope) && canAdvance(flight_);
}

ports::Task GoalConnection::authorizeControl(ports::GoalControlScope scope, pr::CancellationToken token,
                                            std::function<ports::Task(const ports::GoalControlSnapshot&)> run)
{
    if (token.isCancellationRequested() || !controlCurrent(scope)) return pr::failedTask(inactiveControl());
    const auto done = std::make_shared<pr::Promise<void>>();
    ++controlCalls_;
    const auto settle = [this, done](const pr::Result<void>& result) {
        --controlCalls_;
        if (result.hasValue()) done->resolve();
        else done->reject(result.error());
    };
    owner_.lane_.post([this, scope = std::move(scope), token, run = std::move(run), settle](HistoryLane::Storage& db) {
        const auto snapshot = db && !token.isCancellationRequested() ? db->goalControlSnapshot(scope) : std::nullopt;
        return [this, scope, token, snapshot, run, settle] {
            if (!snapshot || token.isCancellationRequested() || !controlCurrent(scope)) {
                settle(pr::Result<void>::failure(inactiveControl()));
                return;
            }
            run(*snapshot).thenOn(scheduler_, settle);
        };
    }, [settle](const QString&) {
        settle(pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigIo, "Cannot verify goal control authorization")));
    });
    return done->task();
}

ports::Task GoalConnection::generate(ports::GoalControlStep step, pr::CancellationToken token,
                                    std::shared_ptr<ports::GoalControlStepReply> output)
{
    const auto scope = step.scope;
    return authorizeControl(scope, token, [this, step = std::move(step), token, output = std::move(output)](const auto&) {
        return owner_.model_->generateGoalControl(step, token, output);
    });
}

ports::Task GoalConnection::invokeTool(ports::GoalControlCall call, pr::CancellationToken token,
                                      std::shared_ptr<ports::GoalControlReceipt> output)
{
    const auto scope = call.scope;
    return authorizeControl(scope, token, [this, call = std::move(call), token, output = std::move(output)](const auto& snapshot) {
        if (!output || !owner_.model_->resolveGoalControl(call, snapshot, token, *output))
            return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Goal control tool call did not match its generation"));
        return pr::completedTask();
    });
}

void GoalConnection::advance(const std::shared_ptr<Flight>& flight, const HistoryGoal& expected, bool resume)
{
    if (!canAdvance(flight)) { release(flight); return; }
    owner_.lane_.post([this, flight, expected, resume, workspace = flight->workspace](HistoryLane::Storage& db) {
        if (flight->stop.token().isCancellationRequested()) return HistoryLane::Delivered([this, flight] { release(flight); });
        requireWorkspace(*db, expected.conversationId, workspace);
        const auto admitted = db->submitGoalRound(expected, flight->route.provider, flight->route.model, flight->route.endpoint, resume);
        return HistoryLane::Delivered([this, flight, admitted, expected] {
            owner_.publishRunDiagnostic(admitted.admission);
            if (!canAdvance(flight)) {
                finish(flight, admitted, HistoryOutcome::Cancelled, {}, {});
                return;
            }
            const auto token = flight->stop.token();
            const auto& id = admitted.round;
            const auto& scope = admitted.controlScope;
            const auto& settings = flight->route;
            const ModelConfig config{ModelProvider::Vllm, settings.model, QUrl(settings.endpoint)};
            const bool accepted = flight->modelControl ?
                owner_.model_->admitGoalControl(scope, config, {expected.objective, expected.roundLimit}, admitted.previousReports, token) :
                owner_.model_->admitGoal(id, config, expected.objective, admitted.previousReports, token);
            if (!accepted) {
                finish(flight, admitted, HistoryOutcome::Failed, {}, tr("无法核验本轮目标范围"));
                return;
            }
            if (flight->modelControl) flight->scope = scope;
            const auto reply = std::make_shared<ports::GoalControlRoundResult>();
            auto running = flight->modelControl ?
                controlService_->invoke([scope, token, reply](auto& port) { return port.run(scope, token, reply); }) :
                service_->invoke([id, token, reply](auto& port) {
                    return port.run(id, token, std::shared_ptr<ports::GoalRoundReply>(reply, &reply->reply));
                });
            running
                .thenOn(scheduler_, [this, flight, admitted, reply](const pr::Result<void>& result) {
                    if (!canAdvance(flight) || (!result.hasValue() && result.error().code == pr::ErrorCode::OperationCancelled)) {
                        finish(flight, admitted, HistoryOutcome::Cancelled, {}, {});
                    } else if (!result.hasValue()) {
                        finish(flight, admitted, HistoryOutcome::Failed, {}, QString::fromStdString(result.error().message));
                    } else if (flight->modelControl ?
                               !owner_.model_->matchesGoalControlReply(admitted.controlScope, *reply) :
                               !owner_.model_->matchesGoalReply(admitted.round, reply->reply)) {
                        finish(flight, admitted, HistoryOutcome::Failed, {}, tr("未能核验该目标报告"));
                    } else finish(flight, admitted, HistoryOutcome::Completed, *reply, reply->reply.report);
                });
            reload(flight->conversation);
        });
    }, [this, flight](const QString& error) { owner_.showError(error); release(flight); });
}

void GoalConnection::finish(const std::shared_ptr<Flight>& flight, const HistoryGoalAdmission& admitted,
                            HistoryOutcome outcome, const ports::GoalControlRoundResult& result, const QString& message)
{
    const auto usage = owner_.model_->usage(admitted.round.runId);
    owner_.model_->release(admitted.round.runId);
    owner_.lane_.post([this, flight, admitted, outcome, result, message, usage](HistoryLane::Storage& db) {
        const auto terminal = flight->stop.token().isCancellationRequested() ? HistoryOutcome::Cancelled : outcome;
        const bool committed = db->finishGoalControlRound(admitted.controlScope, terminal,
            terminal == HistoryOutcome::Cancelled ? QString{} : message.left(8192), result.reply.disposition, usage,
            terminal == HistoryOutcome::Completed ? result.pause : std::nullopt);
        const auto updated = db->goal(admitted.admission.conversationId);
        return [this, flight, updated, committed, terminal, result, admission = admitted.admission] {
            if (committed) owner_.publishRunDiagnostic(admission, terminal);
            if (committed && terminal == HistoryOutcome::Completed && result.reply.disposition == ports::GoalDisposition::Continue &&
                updated && updated->id == flight->goalId && updated->revision == flight->revision &&
                updated->status == HistoryGoalStatus::Ready && canAdvance(flight)) {
                advance(flight, *updated, false);
            } else release(flight);
        };
    }, [this, flight](const QString& error) {
        owner_.showError(error);
        owner_.open_ = false;
        release(flight);
    });
}

void GoalConnection::release(const std::shared_ptr<Flight>& flight)
{
    if (flight_ != flight) return;
    flight_.reset();
    reload(flight->conversation);
}

void GoalConnection::reload(const QString& conversation)
{
    if (conversation == owner_.selected_ && owner_.open_ && !owner_.stopping_) owner_.load(conversation);
    else owner_.render();
}

void GoalConnection::revoke(const QString& conversation)
{
    if (!busyFor(conversation) || flight_->stop.token().isCancellationRequested()) return;
    const auto flight = flight_;
    flight->stop.requestCancel();
    if (flight->goalId.isEmpty()) return;
    mutate(conversation, [conversation, id = flight->goalId, revision = flight->revision](HistoryStore& db) {
        const auto goal = db.goal(conversation);
        if (goal && goal->id == id && goal->revision == revision &&
            (goal->status == HistoryGoalStatus::Running || goal->status == HistoryGoalStatus::Ready)) db.pauseGoal(*goal);
    });
}

void GoalConnection::cancelMove(const QString& conversation, const QString& destination)
{
    if (busyFor(conversation) && flight_->workspace != destination) flight_->stop.requestCancel();
}

void GoalConnection::cancelWorkspaceRemoval(const QString& workspace)
{
    if (flight_ && flight_->workspace == workspace) flight_->stop.requestCancel();
}

void GoalConnection::mutate(const QString& conversation, std::function<void(HistoryStore&)> work)
{
    ++mutations_;
    owner_.lane_.post([this, conversation, work = std::move(work)](HistoryLane::Storage& db) {
        work(*db);
        return [this, conversation] { --mutations_; reload(conversation); };
    }, [this, conversation](const QString& error) {
        --mutations_;
        owner_.showError(error);
        reload(conversation);
    });
    owner_.render();
}
}
