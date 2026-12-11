#include "plan_review_connection.hpp"
#include "session_controller.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;

struct PlanReviewConnection::Decision {
    ports::PlanReviewScope scope;
    ports::PlanReviewDecision value;
    pr::CancellationSource stop;
    pr::CancellationToken binding;
    quint64 generation = 0;
};

void PlanReviewConnection::attach(pr::ServiceRef<ports::PlanReviewPort> service, pr::CancellationToken lifetime)
{
    ++generation_;
    service_ = std::move(service);
    lifetime_ = std::move(lifetime);
    owner_.render();
}

void PlanReviewConnection::detach()
{
    ++generation_;
    service_.reset();
    if (active_) active_->stop.requestCancel();
    owner_.render();
}

bool PlanReviewConnection::available() const
{
    return service_ && !lifetime_.isCancellationRequested() && !owner_.stopping_;
}

bool PlanReviewConnection::current(quint64 generation) const
{
    return available() && generation == generation_;
}

ports::Task PlanReviewConnection::prepare(quint64 generation, ports::PlanReviewScope scope, pr::CancellationToken cancel,
                                         const std::shared_ptr<ports::PlanReviewDraft>& output)
{
    if (!current(generation))
        return pr::failedTask(pr::makeError(pr::ErrorCode::DependencyMissing, "Plan review service unavailable"));
    return service_->invoke([scope = std::move(scope), cancel, binding = lifetime_, output](ports::PlanReviewPort& port) {
        if (cancel.isCancellationRequested() || binding.isCancellationRequested())
            return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Plan review scope retired"));
        return port.prepare(scope, cancel, output);
    });
}

bool PlanReviewConnection::inCurrentScope(const HistoryPlanReview& record) const
{
    const auto& scope = record.draft.scope;
    return owner_.open_ && owner_.historyReady_ && !owner_.filter_.archived && owner_.selected_ == scope.conversationId &&
        owner_.selectedWorkspaceId_ == scope.workspaceId;
}

bool PlanReviewConnection::mayDecide(const HistoryPlanReview& record) const
{
    return available() && !active_ && inCurrentScope(record) &&
        (record.state == HistoryPlanReviewState::Pending || record.state == HistoryPlanReviewState::Decided) &&
        !owner_.runs_.contains(owner_.selected_) && !owner_.admitting_.contains(owner_.selected_) &&
        !owner_.goalAgent_.busyFor(owner_.selected_) && !owner_.schedules_.busyFor(owner_.selected_) &&
        !owner_.userQuestions_.busyFor(owner_.selected_) && !owner_.userQuestions_.waitingFor(owner_.selected_) &&
        !owner_.workflows_.busyFor(owner_.selected_);
}

bool PlanReviewConnection::busyFor(const QString& conversation) const
{
    return active_ && active_->scope.conversationId == conversation;
}

void PlanReviewConnection::cancelFor(const QString& conversation)
{
    if (busyFor(conversation)) active_->stop.requestCancel();
}

void PlanReviewConnection::render()
{
    if (!owner_.page_) return;
    if (!record_ || !owner_.historyReady_ || record_->draft.scope.conversationId != owner_.selected_) {
        owner_.page_->setPlanReview({});
        return;
    }
    const auto& record = *record_;
    auto state = ui::PlanReviewViewState::Expired;
    switch (record.state) {
    case HistoryPlanReviewState::Pending: state = ui::PlanReviewViewState::Pending; break;
    case HistoryPlanReviewState::Decided: state = ui::PlanReviewViewState::Decided; break;
    case HistoryPlanReviewState::Approved: state = ui::PlanReviewViewState::Approved; break;
    case HistoryPlanReviewState::Rejected: state = ui::PlanReviewViewState::Rejected; break;
    case HistoryPlanReviewState::Expired: break;
    }
    QStringList steps;
    for (const auto& step : record.draft.plan.steps) steps.append(step.text);
    owner_.page_->setPlanReview(ui::PlanReviewView{owner_.selected_, owner_.selectedWorkspaceId_, record.draft.scope.runId,
        record.digest, steps, state, record.choice, mayDecide(record)});
}

void PlanReviewConnection::decide(const QString& runId, const QByteArray& digest, ports::PlanReviewChoice choice)
{
    if (!record_ || !mayDecide(*record_) || runId != record_->draft.scope.runId || digest != record_->digest ||
        (record_->state == HistoryPlanReviewState::Decided && record_->choice != choice)) return;
    const ports::PlanReviewDecision value{digest, choice};
    if (!ports::matchesPlanReviewDecision(record_->draft, value)) return;

    const auto request = std::make_shared<Decision>();
    request->scope = record_->draft.scope;
    request->value = value;
    request->binding = lifetime_;
    request->generation = generation_;
    active_ = request;
    const auto page = owner_.page_;
    owner_.render();
    owner_.lane_.post([this, request, page](HistoryLane::Storage& db) {
        const auto record = request->stop.token().isCancellationRequested() || request->binding.isCancellationRequested()
            ? std::nullopt : db->recordPlanReviewDecision(request->scope, request->value);
        return [this, request, page, record] {
            if (!record || !page || page != owner_.page_ || !current(request->generation) ||
                request->stop.token().isCancellationRequested() || !inCurrentScope(*record)) {
                release(request);
                return;
            }
            const auto cancel = request->stop.token();
            service_->invoke([draft = record->draft, value = request->value, cancel,
                              binding = request->binding](ports::PlanReviewPort& port) {
                if (cancel.isCancellationRequested() || binding.isCancellationRequested())
                    return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Plan review scope retired"));
                return port.decide(draft, value, cancel);
            }).thenOn(owner_.scheduler_, [this, request](const pr::Result<void>& result) {
                if (!current(request->generation) || request->stop.token().isCancellationRequested()) {
                    release(request);
                    return;
                }
                if (!result.hasValue()) {
                    release(request, QString::fromStdString(result.error().message));
                    return;
                }
                owner_.lane_.post([this, request](HistoryLane::Storage& db) {
                    if (!request->stop.token().isCancellationRequested() && !request->binding.isCancellationRequested())
                        db->finishPlanReviewDecision(request->scope, request->value);
                    return [this, request] { release(request); };
                }, [this, request](const QString& error) { release(request, error); });
            });
        };
    }, [this, request](const QString& error) { release(request, error); });
}

void PlanReviewConnection::release(const std::shared_ptr<Decision>& request, const QString& error)
{
    if (active_ != request) return;
    active_.reset();
    if (!owner_.stopping_ && owner_.selected_ == request->scope.conversationId) {
        if (!error.isEmpty()) owner_.showError(error);
        owner_.load(owner_.selected_);
    } else owner_.render();
}

} // namespace loom_ai
