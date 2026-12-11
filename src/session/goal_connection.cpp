#include "goal_connection.hpp"
#include "session_controller.hpp"
#include <algorithm>
#include <stdexcept>
#include <vector>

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
    std::optional<HistoryGoalSearchSelection> searchSelection;
    std::optional<ports::GoalWorkspaceSearchRequest> searchRequest;
    std::optional<ports::GoalWorkspaceSearchInvocation> pendingSearch;
    ui::Approval searchApproval;
    int unresolvedScopeChanges = 0;
    std::vector<std::function<void()>> afterScopeChange;
    pr::CancellationToken filesLifetime;
    pr::CancellationToken literalLifetime;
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
    if (flight_ && !flight_->modelControl && !flight_->searchSelection) revoke(flight_->conversation);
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
    if (flight_ && flight_->modelControl && !flight_->searchSelection) revoke(flight_->conversation);
    owner_.render();
}

void GoalConnection::attach(pr::ServiceRef<ports::GoalWorkspaceSearchRoundPort> service, pr::CancellationToken lifetime)
{
    detachSearchRound();
    searchRound_ = std::move(service);
    searchRoundLifetime_ = lifetime;
    owner_.render();
}

void GoalConnection::attach(pr::ServiceRef<ports::WorkspaceSearchToolPort> service, pr::CancellationToken lifetime)
{
    detachSearchTool();
    searchTool_ = std::move(service);
    searchToolLifetime_ = lifetime;
    owner_.render();
}

void GoalConnection::detachSearchRound()
{
    searchRound_.reset();
    if (flight_ && flight_->searchSelection) revoke(flight_->conversation);
    owner_.render();
}

void GoalConnection::detachSearchTool()
{
    searchTool_.reset();
    if (flight_ && flight_->searchSelection) revoke(flight_->conversation);
    owner_.render();
}

bool GoalConnection::searchAvailable() const
{
    return searchRound_ && searchTool_ && !searchRoundLifetime_.isCancellationRequested() &&
        !searchToolLifetime_.isCancellationRequested() && owner_.files_.available() && owner_.fileSearch_.available();
}

QString GoalConnection::searchGeneration() const
{
    if (!searchAvailable()) return {};
    ports::ToolDescription tool;
    const auto result = searchTool_->withService([&](auto& port) { tool = port.describe(); });
    return result.hasValue() && tool.name == ports::workspaceSearchToolName &&
        tool.function.value("name").toString() == tool.name ? tool.generation : QString{};
}

bool GoalConnection::searchScopeCurrent(const ports::WorkspaceSearchScope& scope) const
{
    if (scope.workspaceId.isEmpty()) return false;
    const auto it = std::find_if(owner_.workspaces_.cbegin(), owner_.workspaces_.cend(), [&](const HistoryWorkspace& workspace) {
        return workspace.id == scope.workspaceId && workspace.rootPath == scope.root.path && workspace.rootIdentity == scope.root.identity;
    });
    return it != owner_.workspaces_.cend() && !scope.root.identity.isEmpty();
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
    if (searchRound_ && searchRoundLifetime_.isCancellationRequested()) detachSearchRound();
    if (searchTool_ && searchToolLifetime_.isCancellationRequested()) detachSearchTool();
    if (flight_ && flight_->searchSelection &&
        (flight_->filesLifetime.isCancellationRequested() || flight_->literalLifetime.isCancellationRequested() ||
         !searchAvailable())) revoke(flight_->conversation);
}

bool GoalConnection::busy() const { return flight_ || mutations_ || controlCalls_; }
bool GoalConnection::busyFor(const QString& conversation) const { return flight_ && flight_->conversation == conversation; }

void GoalConnection::selectRecord(std::optional<HistoryGoal> goal) { record_ = std::move(goal); }

void GoalConnection::render()
{
    if (!owner_.page_) return;
    const bool active = busyFor(owner_.selected_);
    const bool routeAvailable = available() || searchAvailable();
    const bool visible = owner_.open_ && !owner_.stopping_ && (routeAvailable || record_ || active);
    const bool idle = !owner_.runs_.contains(owner_.selected_) && !owner_.admitting_.contains(owner_.selected_) &&
                      !owner_.schedules_.busyFor(owner_.selected_) && !owner_.planReviews_.busyFor(owner_.selected_) &&
                      !owner_.userQuestions_.busyFor(owner_.selected_) && !owner_.userQuestions_.waitingFor(owner_.selected_) &&
                      !owner_.workflowBusyFor(owner_.selected_) &&
                      !owner_.summaries_.busy();
    const bool ready = visible && owner_.historyReady_ && !owner_.filter_.archived && !mutations_;
    const bool canRun = ready && idle && !flight_ && routeAvailable && validRoute(owner_.settings_);
    ui::GoalPanelState state;
    state.visible = visible;
    state.canOpen = visible && (owner_.historyReady_ || active);
    state.model = owner_.settings_.model;
    state.endpoint = owner_.settings_.endpoint;
    state.modelControl = available(true);
    state.workspaceId = owner_.selected_.isEmpty() ? owner_.filter_.workspace.value_or(QString{}) : owner_.selectedWorkspaceId_;
    if (canRun && !state.workspaceId.isEmpty()) state.workspaceSearchGeneration = searchGeneration();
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
    } else if (!routeAvailable) {
        state.status = state.status.isEmpty() ? tr("需要支持目标执行的 Agent") :
            tr("%1 启用支持目标执行的 Agent 后可运行。").arg(state.status);
    } else if (!validRoute(owner_.settings_)) {
        state.status = state.status.isEmpty() ? tr("请选择本机 vLLM 模型。") :
            tr("%1 选择本机 vLLM 模型后可运行。").arg(state.status);
    }
    owner_.page_->setGoalState(std::move(state));
}

void GoalConnection::request(const QString& conversation, const QString& goalId, quint64 revision, ui::GoalAction action,
                             const QString& objective, int limit, const Settings& settings, bool modelControl,
                             const QString& workspaceId, const std::optional<ports::WorkspaceSearchScope>& search,
                             const QString& searchGenerationAtOpen)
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
    const bool routeAvailable = search ?
        !searchGenerationAtOpen.isEmpty() && searchGenerationAtOpen == searchGeneration() &&
            search->workspaceId == workspaceId && !owner_.files_.changingRoot(workspaceId) && searchScopeCurrent(*search) :
        available(modelControl) && modelControl == available(true);
    if (!routeAvailable || flight_ ||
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
    if (search) {
        flight->searchSelection = HistoryGoalSearchSelection{*search, searchGenerationAtOpen};
        flight->filesLifetime = owner_.files_.lifetime();
        flight->literalLifetime = owner_.fileSearch_.lifetime();
    }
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
    const bool routeAvailable = flight->searchSelection ?
        searchAvailable() && !flight->filesLifetime.isCancellationRequested() && !flight->literalLifetime.isCancellationRequested() &&
            searchScopeCurrent(flight->searchSelection->scope) : available(flight->modelControl);
    return flight_ == flight && routeAvailable && !owner_.stopping_ && owner_.open_ &&
        !owner_.filter_.archived && owner_.selected_ == flight->conversation &&
        sameRoute(owner_.settings_, flight->route) && !flight->stop.token().isCancellationRequested();
}

bool GoalConnection::controlCurrent(const ports::GoalControlScope& scope) const
{
    return flight_ && flight_->scope && ports::sameGoalControlScope(*flight_->scope, scope) && canAdvance(flight_);
}

ui::Approval GoalConnection::approval() const
{
    return flight_ && canAdvance(flight_) ? flight_->searchApproval : ui::Approval{};
}

void GoalConnection::searchUpdate(const std::shared_ptr<Flight>& flight, const ports::PublicUpdate& event)
{
    if (event.kind != "approval_requested" || !canAdvance(flight) || !flight->pendingSearch ||
        !flight->searchRequest || !flight->searchApproval.id.isEmpty() || flight->pendingSearch->actionId != event.id) return;
    const auto& request = *flight->searchRequest;
    const auto& invocation = *flight->pendingSearch;
    const auto& directory = flight->searchSelection->scope.relativeDirectory;
    const auto display = directory.isEmpty() ? tr("工作区根目录") : directory;
    flight->searchApproval = {request.scope.round.runId + "/" + event.id, tr("允许本轮检索？"),
        tr("查询 %1\n目录 %2\n将获准的命中节录发送到 %3\n%4")
            .arg(invocation.call.query, display, flight->route.model, flight->route.endpoint), request.scope.round.runId, false};
    owner_.render();
}

bool GoalConnection::decideSearch(const QString& action, bool allow)
{
    const auto flight = flight_;
    if (!flight || flight->searchApproval.id.isEmpty() || flight->searchApproval.id != action) return false;
    flight->searchApproval = {};
    if (!canAdvance(flight) || !flight->pendingSearch || !flight->searchRequest) {
        revoke(flight->conversation);
        return true;
    }
    const auto request = *flight->searchRequest;
    const auto invocation = *flight->pendingSearch;
    ++mutations_;
    owner_.render();
    owner_.lane_.post([this, flight, request, invocation, allow, scope = flight->searchSelection->scope](HistoryLane::Storage& db) {
        const bool saved = db && !flight->stop.token().isCancellationRequested() &&
            db->decideGoalWorkspaceSearch(request, scope, invocation, allow);
        return [this, flight, request, invocation, allow, saved] {
            --mutations_;
            if (!controlCurrent(request.scope) || !flight->pendingSearch) return;
            if (!saved) {
                revoke(flight->conversation);
                return;
            }
            whenSearchScopeStable(flight, [this, flight, invocation, allow] { deliverSearchDecision(flight, invocation, allow); });
        };
    }, [this, flight](const QString& error) {
        --mutations_;
        if (flight_ == flight) {
            owner_.showError(error);
            revoke(flight->conversation);
        }
    });
    return true;
}

void GoalConnection::deliverSearchDecision(const std::shared_ptr<Flight>& flight,
                                           const ports::GoalWorkspaceSearchInvocation& invocation, bool allow)
{
    if (!controlCurrent(invocation.call.scope) || !flight->pendingSearch ||
        flight->pendingSearch->actionId != invocation.actionId) return;
    const auto& run = invocation.call.scope.round.runId;
    const auto& action = invocation.actionId;
    if (!owner_.model_->approveWorkspaceSearch(run, action, allow) && allow) {
        revoke(flight->conversation);
        return;
    }
    bool accepted = false;
    const auto result = searchTool_->withService([&](auto& port) { accepted = port.answer(run, action, allow); });
    if (!result.hasValue() || !accepted) revoke(flight->conversation);
}

ports::Task GoalConnection::authorizeControl(ports::GoalControlScope scope, pr::CancellationToken token,
                                            std::function<ports::Task(const ports::GoalControlSnapshot&)> run)
{
    if (token.isCancellationRequested() || !controlCurrent(scope)) return pr::failedTask(inactiveControl());
    const auto done = std::make_shared<pr::Promise<void>>();
    const auto flight = flight_;
    const auto searchRequest = flight_->searchRequest;
    const auto searchScope = searchRequest ? flight_->searchSelection->scope : ports::WorkspaceSearchScope{};
    ++controlCalls_;
    const auto settle = [this, done](const pr::Result<void>& result) {
        --controlCalls_;
        if (result.hasValue()) done->resolve();
        else done->reject(result.error());
    };
    owner_.lane_.post([this, flight, scope = std::move(scope), searchRequest, searchScope, token, run = std::move(run), settle](HistoryLane::Storage& db) {
        std::optional<ports::GoalControlSnapshot> snapshot;
        if (db && !token.isCancellationRequested())
            snapshot = searchRequest ? db->goalWorkspaceSearchSnapshot(*searchRequest, searchScope) : db->goalControlSnapshot(scope);
        return [this, flight, scope, token, snapshot, run, settle] {
            whenSearchScopeStable(flight, [this, scope, token, snapshot, run, settle] {
                if (!snapshot || token.isCancellationRequested() || !controlCurrent(scope)) {
                    settle(pr::Result<void>::failure(inactiveControl()));
                    return;
                }
                run(*snapshot).thenOn(scheduler_, settle);
            });
        };
    }, [settle](const QString&) {
        settle(pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigIo, "Cannot verify goal control authorization")));
    });
    return done->task();
}

ports::Task GoalConnection::generate(ports::GoalControlStep step, pr::CancellationToken token,
                                    std::shared_ptr<ports::GoalControlStepReply> output)
{
    if (flight_ && flight_->searchRequest) return pr::failedTask(inactiveControl());
    const auto scope = step.scope;
    return authorizeControl(scope, token, [this, step = std::move(step), token, output = std::move(output)](const auto&) {
        return owner_.model_->generateGoalControl(step, token, output);
    });
}

ports::Task GoalConnection::generate(ports::GoalWorkspaceSearchStep step, pr::CancellationToken token,
                                     std::shared_ptr<ports::GoalWorkspaceSearchStepReply> output)
{
    if (!flight_ || !flight_->searchRequest) return pr::failedTask(inactiveControl());
    const auto scope = step.scope;
    return authorizeControl(scope, token, [this, step = std::move(step), token, output = std::move(output)](const auto&) {
        return owner_.model_->generateGoalWorkspaceSearch(step, token, output);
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

ports::Task GoalConnection::search(ports::GoalWorkspaceSearchInvocation invocation, pr::CancellationToken token,
                                   std::shared_ptr<ports::GoalWorkspaceSearchReceipt> output)
{
    if (!flight_ || !flight_->searchRequest || !output) return pr::failedTask(inactiveControl());
    const auto scope = invocation.call.scope;
    return authorizeControl(scope, token, [this, flight = flight_, invocation = std::move(invocation), token, output](const auto& snapshot) {
        const auto reserved = owner_.model_->reserveGoalWorkspaceSearch(invocation, snapshot, token);
        if (!reserved.hasValue()) return pr::failedTask(reserved.error());
        flight->pendingSearch = invocation;
        const auto toolReply = std::make_shared<ports::ToolReply>();
        const auto finished = std::make_shared<pr::Promise<void>>();
        const auto settle = [finished](const pr::Result<void>& status) {
            if (status.hasValue()) finished->resolve();
            else finished->reject(status.error());
        };
        searchTool_->invoke([this, flight, action = reserved.value(), token, toolReply](auto& port) {
            return port.execute(action, token, [this, flight](const auto& event) { searchUpdate(flight, event); }, toolReply);
        }).thenOn(scheduler_, [this, flight, invocation, token, output, toolReply, settle](const pr::Result<void>& status) {
            flight->searchApproval = {};
            flight->pendingSearch.reset();
            if (flight_ == flight) owner_.render();
            if (!status.hasValue()) {
                settle(status);
                return;
            }
            authorizeControl(invocation.call.scope, token, [this, invocation, token, output, toolReply](const auto& current) {
                if (!owner_.model_->settleGoalWorkspaceSearch(invocation, current, *toolReply, token, *output))
                    return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Goal search receipt did not match its invocation"));
                return pr::completedTask();
            }).thenOn(scheduler_, settle);
        });
        return finished->task();
    });
}

void GoalConnection::advance(const std::shared_ptr<Flight>& flight, const HistoryGoal& expected, bool resume)
{
    if (!canAdvance(flight)) { release(flight); return; }
    owner_.lane_.post([this, flight, expected, resume, workspace = flight->workspace,
                      searchSelection = flight->searchSelection](HistoryLane::Storage& db) {
        if (flight->stop.token().isCancellationRequested()) return HistoryLane::Delivered([this, flight] { release(flight); });
        requireWorkspace(*db, expected.conversationId, workspace);
        const auto admitted = db->submitGoalRound(expected, flight->route.provider, flight->route.model, flight->route.endpoint,
                                                 resume, searchSelection);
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
            const ports::GoalControlSnapshot snapshot{expected.objective, expected.roundLimit};
            flight->searchRequest = admitted.searchRequest;
            if (flight->modelControl || admitted.searchRequest) flight->scope = scope;
            bool accepted;
            if (flight->searchSelection) {
                accepted = admitted.searchRequest && owner_.model_->admitGoalWorkspaceSearch(*admitted.searchRequest, config, snapshot,
                    flight->searchSelection->scope, admitted.previousReports, token,
                    [this, scope] { return controlCurrent(scope); });
            } else if (flight->modelControl) {
                accepted = owner_.model_->admitGoalControl(scope, config, snapshot, admitted.previousReports, token);
            } else {
                accepted = owner_.model_->admitGoal(id, config, expected.objective, admitted.previousReports, token);
            }
            if (!accepted) {
                finish(flight, admitted, HistoryOutcome::Failed, {}, tr("无法核验本轮目标范围"));
                return;
            }
            const auto reply = std::make_shared<ports::GoalWorkspaceSearchRoundResult>();
            const auto running = [&] {
                if (admitted.searchRequest) return searchRound_->invoke([request = *admitted.searchRequest, token, reply](auto& port) {
                    return port.run(request, token, reply);
                });
                if (flight->modelControl) return controlService_->invoke([scope, token, reply](auto& port) {
                    return port.run(scope, token, std::shared_ptr<ports::GoalControlRoundResult>(reply, &reply->goal));
                });
                return service_->invoke([id, token, reply](auto& port) {
                    return port.run(id, token, std::shared_ptr<ports::GoalRoundReply>(reply, &reply->goal.reply));
                });
            }();
            running
                .thenOn(scheduler_, [this, flight, admitted, reply](const pr::Result<void>& result) {
                    if (!canAdvance(flight) || (!result.hasValue() && result.error().code == pr::ErrorCode::OperationCancelled)) {
                        finish(flight, admitted, HistoryOutcome::Cancelled, {}, {});
                    } else if (!result.hasValue()) {
                        finish(flight, admitted, HistoryOutcome::Failed, {}, QString::fromStdString(result.error().message));
                    } else {
                        const bool valid = admitted.searchRequest ?
                            owner_.model_->matchesGoalWorkspaceSearchReply(*admitted.searchRequest, *reply) :
                            flight->modelControl ? owner_.model_->matchesGoalControlReply(admitted.controlScope, reply->goal) :
                                                   owner_.model_->matchesGoalReply(admitted.round, reply->goal.reply);
                        const auto search = valid && admitted.searchRequest ?
                            owner_.model_->goalWorkspaceSearchResult(*admitted.searchRequest) : std::nullopt;
                        if (!valid || reply->search.has_value() != search.has_value())
                            finish(flight, admitted, HistoryOutcome::Failed, {}, tr("未能核验该目标报告"));
                        else finish(flight, admitted, HistoryOutcome::Completed, reply->goal, reply->goal.reply.report, search);
                    }
                });
            reload(flight->conversation);
        });
    }, [this, flight](const QString& error) { owner_.showError(error); release(flight); });
}

void GoalConnection::finish(const std::shared_ptr<Flight>& flight, const HistoryGoalAdmission& admitted,
                            HistoryOutcome outcome, const ports::GoalControlRoundResult& result, const QString& message,
                            std::optional<HistoryGoalSearchResult> search)
{
    const auto usage = owner_.model_->usage(admitted.round.runId);
    owner_.model_->release(admitted.round.runId);
    owner_.lane_.post([this, flight, admitted, outcome, result, message, usage, search = std::move(search)](HistoryLane::Storage& db) {
        auto terminal = flight->stop.token().isCancellationRequested() ? HistoryOutcome::Cancelled : outcome;
        bool committed = db->finishGoalControlRound(admitted.controlScope, terminal,
            terminal == HistoryOutcome::Cancelled ? QString{} : message.left(8192), result.reply.disposition, usage,
            terminal == HistoryOutcome::Completed ? result.pause : std::nullopt,
            terminal == HistoryOutcome::Completed ? search : std::nullopt);
        if (!committed && terminal == HistoryOutcome::Completed && db->goalControlSnapshot(admitted.controlScope)) {
            terminal = HistoryOutcome::Failed;
            committed = db->finishGoalControlRound(admitted.controlScope, terminal, tr("无法核验目标轮结算"),
                                                   ports::GoalDisposition::Blocked, usage);
        }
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

std::function<void(bool)> GoalConnection::holdSearchScopeChange(const QString& workspace, const QString& conversation)
{
    const auto flight = flight_;
    if (!flight || !flight->searchSelection || (!workspace.isEmpty() && workspace != flight->workspace) ||
        (!conversation.isEmpty() && conversation != flight->conversation)) return {};
    ++flight->unresolvedScopeChanges;
    return [flight](bool changed) {
        if (changed) flight->stop.requestCancel();
        if (--flight->unresolvedScopeChanges) return;
        auto work = std::move(flight->afterScopeChange);
        flight->afterScopeChange.clear();
        for (auto& deliver : work) deliver();
    };
}

void GoalConnection::whenSearchScopeStable(const std::shared_ptr<Flight>& flight, std::function<void()> work)
{
    if (flight->unresolvedScopeChanges) flight->afterScopeChange.push_back(std::move(work));
    else work();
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
