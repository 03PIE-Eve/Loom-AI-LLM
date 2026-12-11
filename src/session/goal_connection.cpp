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
    if (key == "completed") return QObject::tr("目标已完成。");
    if (key == "running" || key == "pending") return QObject::tr("正在执行目标。");
    if (key == "paused") return QObject::tr("目标已暂停。");
    return {};
}
}

struct GoalConnection::Flight {
    QString conversation, goalId;
    quint64 revision = 0;
    Settings route;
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
    if (flight_) revoke(flight_->conversation);
    owner_.render();
}

bool GoalConnection::available() const { return service_ && !lifetime_.isCancellationRequested(); }
void GoalConnection::poll() { if (service_ && !available()) detach(); }
bool GoalConnection::busy() const { return flight_ || mutations_; }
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
                      !owner_.workflows_.busyFor(owner_.selected_) &&
                      !owner_.summaries_.busy();
    const bool ready = visible && owner_.historyReady_ && !owner_.filter_.archived && !mutations_;
    const bool canRun = ready && idle && !flight_ && available() && validRoute(owner_.settings_);
    ui::GoalPanelState state;
    state.visible = visible;
    state.canOpen = visible && (owner_.historyReady_ || active);
    state.model = owner_.settings_.model;
    state.endpoint = owner_.settings_.endpoint;
    state.maySave = canRun;
    if (record_) {
        state.goalId = record_->id;
        state.revision = record_->revision;
        state.objective = record_->objective;
        state.admittedRounds = record_->admittedRounds;
        state.roundLimit = record_->roundLimit;
        state.status = detail(record_->statusDetail);
        state.mayResume = canRun && record_->admittedRounds < record_->roundLimit &&
            record_->status != HistoryGoalStatus::Completed && record_->status != HistoryGoalStatus::Running;
        state.mayClear = ready && !active;
    }
    if (active) {
        const bool stopped = flight_->stop.token().isCancellationRequested();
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
                             const QString& objective, int limit, const Settings& settings)
{
    if (!owner_.open_ || owner_.stopping_ || owner_.selected_ != conversation) return;
    if (action == ui::GoalAction::Pause) { revoke(conversation); return; }
    if (!owner_.historyReady_ || owner_.filter_.archived || mutations_ ||
        (record_ ? record_->id != goalId || record_->revision != revision : !goalId.isEmpty())) return;
    if (action == ui::GoalAction::Clear && record_ && !busyFor(conversation)) {
        const auto previous = *record_;
        mutate(conversation, [previous](HistoryStore& db) {
            if (!db.clearGoal(previous)) throw std::runtime_error("The goal changed before it could be cleared.");
        });
        return;
    }
    if (!available() || flight_ || owner_.runs_.contains(conversation) || owner_.admitting_.contains(conversation) ||
        owner_.schedules_.busyFor(conversation) || owner_.planReviews_.busyFor(conversation) || owner_.summaries_.busy() ||
        owner_.userQuestions_.busyFor(conversation) || owner_.userQuestions_.waitingFor(conversation) || owner_.workflows_.busyFor(conversation) ||
        !sameRoute(owner_.settings_, settings) || !validRoute(settings)) return;
    if (action == ui::GoalAction::Resume && !record_) return;
    if (action == ui::GoalAction::SaveAndRun &&
        (objective.isEmpty() || objective.size() > 8192 || limit < 1 || limit > ports::maxGoalRounds)) return;
    if (action != ui::GoalAction::SaveAndRun && action != ui::GoalAction::Resume) return;

    const auto flight = std::make_shared<Flight>();
    flight->conversation = conversation;
    flight->route = settings;
    flight_ = flight;
    if (action == ui::GoalAction::Resume) {
        flight->goalId = record_->id;
        flight->revision = record_->revision;
        advance(flight, *record_, record_->status != HistoryGoalStatus::Ready);
    } else {
        owner_.lane_.post([this, flight, previous = record_, objective, limit, workspace = owner_.filter_.workspace.value_or(QString{})](HistoryLane::Storage& db) {
            if (flight->stop.token().isCancellationRequested()) return HistoryLane::Delivered([this, flight] { release(flight); });
            const auto saved = previous ? db->editGoal(*previous, objective, limit) :
                               db->createGoal(flight->conversation, objective, limit, workspace);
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
    return flight_ == flight && available() && !owner_.stopping_ && owner_.open_ &&
        !owner_.filter_.archived && owner_.selected_ == flight->conversation &&
        sameRoute(owner_.settings_, flight->route) && !flight->stop.token().isCancellationRequested();
}

void GoalConnection::advance(const std::shared_ptr<Flight>& flight, const HistoryGoal& expected, bool resume)
{
    if (!canAdvance(flight)) { release(flight); return; }
    owner_.lane_.post([this, flight, expected, resume](HistoryLane::Storage& db) {
        if (flight->stop.token().isCancellationRequested()) return HistoryLane::Delivered([this, flight] { release(flight); });
        const auto admitted = db->submitGoalRound(expected, flight->route.provider, flight->route.model, flight->route.endpoint, resume);
        return HistoryLane::Delivered([this, flight, admitted, objective = expected.objective] {
            owner_.publishRunDiagnostic(admitted.admission);
            if (!canAdvance(flight)) {
                finish(flight, admitted, HistoryOutcome::Cancelled, {}, {});
                return;
            }
            const auto token = flight->stop.token();
            const auto& id = admitted.round;
            const auto& settings = flight->route;
            const ModelConfig config{ModelProvider::Vllm, settings.model, QUrl(settings.endpoint)};
            if (!owner_.model_->admitGoal(id, config, objective, admitted.previousReports, token)) {
                finish(flight, admitted, HistoryOutcome::Failed, {}, tr("无法核验本轮目标范围"));
                return;
            }
            const auto reply = std::make_shared<ports::GoalRoundReply>();
            service_->invoke([id, token, reply](auto& port) { return port.run(id, token, reply); })
                .thenOn(scheduler_, [this, flight, admitted, reply](const pr::Result<void>& result) {
                    if (!canAdvance(flight) || (!result.hasValue() && result.error().code == pr::ErrorCode::OperationCancelled)) {
                        finish(flight, admitted, HistoryOutcome::Cancelled, {}, {});
                    } else if (!result.hasValue()) {
                        finish(flight, admitted, HistoryOutcome::Failed, {}, QString::fromStdString(result.error().message));
                    } else if (!owner_.model_->matchesGoalReply(admitted.round, *reply)) {
                        finish(flight, admitted, HistoryOutcome::Failed, {}, tr("未能核验该目标报告"));
                    } else finish(flight, admitted, HistoryOutcome::Completed, *reply, reply->report);
                });
            reload(flight->conversation);
        });
    }, [this, flight](const QString& error) { owner_.showError(error); release(flight); });
}

void GoalConnection::finish(const std::shared_ptr<Flight>& flight, const HistoryGoalAdmission& admitted,
                            HistoryOutcome outcome, const ports::GoalRoundReply& result, const QString& message)
{
    const auto usage = owner_.model_->usage(admitted.round.runId);
    owner_.model_->release(admitted.round.runId);
    owner_.lane_.post([this, flight, admitted, outcome, result, message, usage](HistoryLane::Storage& db) {
        const auto terminal = flight->stop.token().isCancellationRequested() ? HistoryOutcome::Cancelled : outcome;
        const bool committed = db->finishGoalRound(admitted.round, admitted.admission.attemptId, terminal,
            terminal == HistoryOutcome::Cancelled ? QString{} : message.left(8192), result.disposition, usage);
        const auto updated = db->goal(admitted.admission.conversationId);
        return [this, flight, updated, committed, terminal, result, admission = admitted.admission] {
            if (committed) owner_.publishRunDiagnostic(admission, terminal);
            if (committed && terminal == HistoryOutcome::Completed && result.disposition == ports::GoalDisposition::Continue &&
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
