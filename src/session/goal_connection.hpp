#pragma once

#include "history_lane.hpp"
#include "workbench_view.hpp"
#include <loom_ai/conversation_goal.hpp>
#include <plugin_runtime/qt/scheduler.hpp>

namespace loom_ai {

class SessionController;

class GoalConnection final : public QObject {
public:
    explicit GoalConnection(SessionController& owner);
    void bind(loom::ai::ui::WorkbenchView& view);
    void attach(plugin_runtime::ServiceRef<ports::GoalRoundPort> service, plugin_runtime::CancellationToken lifetime);
    void detach();
    void poll();
    void selectRecord(std::optional<HistoryGoal> goal);
    void render();
    void revoke(const QString& conversation);
    bool busyFor(const QString& conversation) const;
    bool busy() const;

private:
    struct Flight;
    using Settings = loom::ai::ui::ModelSettings;
    void request(const QString& conversation, const QString& goalId, quint64 revision,
                 loom::ai::ui::GoalAction action, const QString& objective, int limit, const Settings& settings);
    bool available() const;
    bool canAdvance(const std::shared_ptr<Flight>& flight) const;
    void advance(const std::shared_ptr<Flight>& flight, const HistoryGoal& expected, bool resume);
    void finish(const std::shared_ptr<Flight>& flight, const HistoryGoalAdmission& admitted,
                HistoryOutcome outcome, const ports::GoalRoundReply& result, const QString& message);
    void release(const std::shared_ptr<Flight>& flight);
    void reload(const QString& conversation);
    void mutate(const QString& conversation, std::function<void(HistoryStore&)> work);

    SessionController& owner_;
    QPointer<loom::ai::ui::WorkbenchView> view_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::optional<plugin_runtime::ServiceRef<ports::GoalRoundPort>> service_;
    plugin_runtime::CancellationToken lifetime_;
    std::optional<HistoryGoal> record_;
    std::shared_ptr<Flight> flight_;
    int mutations_ = 0;
};

}
