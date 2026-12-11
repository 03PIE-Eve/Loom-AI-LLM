#pragma once

#include "history_store.hpp"
#include <loom_ai/plan_review.hpp>

namespace loom_ai {

class SessionController;

class PlanReviewConnection final {
public:
    explicit PlanReviewConnection(SessionController& owner) : owner_(owner) {}
    void attach(plugin_runtime::ServiceRef<ports::PlanReviewPort>, plugin_runtime::CancellationToken);
    void detach();
    bool available() const;
    bool current(quint64 generation) const;
    quint64 generation() const { return generation_; }
    plugin_runtime::CancellationToken lifetime() const { return lifetime_; }
    ports::Task prepare(quint64 generation, ports::PlanReviewScope, plugin_runtime::CancellationToken,
                        const std::shared_ptr<ports::PlanReviewDraft>&);
    void selectRecord(std::optional<HistoryPlanReview> record) { record_ = std::move(record); }
    void render();
    void decide(const QString& runId, const QByteArray& digest, ports::PlanReviewChoice);
    bool busy() const { return bool(active_); }
    bool busyFor(const QString& conversation) const;
    void cancelFor(const QString& conversation);

private:
    struct Decision;
    bool inCurrentScope(const HistoryPlanReview&) const;
    bool mayDecide(const HistoryPlanReview&) const;
    void release(const std::shared_ptr<Decision>&, const QString& error = {});

    SessionController& owner_;
    std::optional<plugin_runtime::ServiceRef<ports::PlanReviewPort>> service_;
    plugin_runtime::CancellationToken lifetime_;
    quint64 generation_ = 0;
    std::optional<HistoryPlanReview> record_;
    std::shared_ptr<Decision> active_;
};

} // namespace loom_ai
