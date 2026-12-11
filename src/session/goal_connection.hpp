#pragma once

#include "history_lane.hpp"
#include "workbench_view.hpp"
#include <loom_ai/goal_workspace_search.hpp>
#include <plugin_runtime/qt/scheduler.hpp>

namespace loom_ai {

class SessionController;

class GoalConnection final : public QObject, public ports::GoalControlModelPort, public ports::GoalWorkspaceSearchModelPort {
public:
    explicit GoalConnection(SessionController& owner);
    void bind(loom::ai::ui::WorkbenchView& view);
    void attach(plugin_runtime::ServiceRef<ports::GoalRoundPort> service, plugin_runtime::CancellationToken lifetime);
    void attach(plugin_runtime::ServiceRef<ports::GoalControlRoundPort> service, plugin_runtime::CancellationToken lifetime);
    void attach(plugin_runtime::ServiceRef<ports::GoalWorkspaceSearchRoundPort> service, plugin_runtime::CancellationToken lifetime);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceSearchToolPort> service, plugin_runtime::CancellationToken lifetime);
    void detach();
    void detachControl();
    void detachSearchRound();
    void detachSearchTool();
    void poll();
    void selectRecord(std::optional<HistoryGoal> goal);
    void render();
    void revoke(const QString& conversation);
    void cancelMove(const QString& conversation, const QString& destination);
    void cancelWorkspaceRemoval(const QString& workspace);
    std::function<void(bool)> holdSearchScopeChange(const QString& workspace, const QString& conversation = {});
    loom::ai::ui::Approval approval() const;
    bool decideSearch(const QString& action, bool allow);
    bool busyFor(const QString& conversation) const;
    bool busy() const;

    ports::Task generate(ports::GoalControlStep, plugin_runtime::CancellationToken,
                         std::shared_ptr<ports::GoalControlStepReply>) override;
    ports::Task invokeTool(ports::GoalControlCall, plugin_runtime::CancellationToken,
                           std::shared_ptr<ports::GoalControlReceipt>) override;
    ports::Task generate(ports::GoalWorkspaceSearchStep, plugin_runtime::CancellationToken,
                         std::shared_ptr<ports::GoalWorkspaceSearchStepReply>) override;
    ports::Task search(ports::GoalWorkspaceSearchInvocation, plugin_runtime::CancellationToken,
                       std::shared_ptr<ports::GoalWorkspaceSearchReceipt>) override;

private:
    struct Flight;
    using Settings = loom::ai::ui::ModelSettings;
    void request(const QString& conversation, const QString& goalId, quint64 revision,
                 loom::ai::ui::GoalAction action, const QString& objective, int limit, const Settings& settings,
                 bool modelControl, const QString& workspaceId,
                 const std::optional<ports::WorkspaceSearchScope>& search, const QString& searchGeneration);
    bool available(bool modelControl) const;
    bool available() const { return available(true) || available(false); }
    bool canAdvance(const std::shared_ptr<Flight>& flight) const;
    bool controlCurrent(const ports::GoalControlScope&) const;
    bool searchAvailable() const;
    QString searchGeneration() const;
    bool searchScopeCurrent(const ports::WorkspaceSearchScope&) const;
    ports::Task authorizeControl(ports::GoalControlScope, plugin_runtime::CancellationToken,
                                std::function<ports::Task(const ports::GoalControlSnapshot&)>);
    void advance(const std::shared_ptr<Flight>& flight, const HistoryGoal& expected, bool resume);
    void finish(const std::shared_ptr<Flight>& flight, const HistoryGoalAdmission& admitted,
                HistoryOutcome outcome, const ports::GoalControlRoundResult& result, const QString& message,
                std::optional<HistoryGoalSearchResult> search = {});
    void searchUpdate(const std::shared_ptr<Flight>& flight, const ports::PublicUpdate&);
    void deliverSearchDecision(const std::shared_ptr<Flight>&, const ports::GoalWorkspaceSearchInvocation&, bool allow);
    void whenSearchScopeStable(const std::shared_ptr<Flight>&, std::function<void()> work);
    void release(const std::shared_ptr<Flight>& flight);
    void reload(const QString& conversation);
    void mutate(const QString& conversation, std::function<void(HistoryStore&)> work);

    SessionController& owner_;
    QPointer<loom::ai::ui::WorkbenchView> view_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::optional<plugin_runtime::ServiceRef<ports::GoalRoundPort>> service_;
    plugin_runtime::CancellationToken lifetime_;
    std::optional<plugin_runtime::ServiceRef<ports::GoalControlRoundPort>> controlService_;
    plugin_runtime::CancellationToken controlLifetime_;
    std::optional<plugin_runtime::ServiceRef<ports::GoalWorkspaceSearchRoundPort>> searchRound_;
    plugin_runtime::CancellationToken searchRoundLifetime_;
    std::optional<plugin_runtime::ServiceRef<ports::WorkspaceSearchToolPort>> searchTool_;
    plugin_runtime::CancellationToken searchToolLifetime_;
    std::optional<HistoryGoal> record_;
    std::shared_ptr<Flight> flight_;
    int mutations_ = 0;
    int controlCalls_ = 0;
};

}
