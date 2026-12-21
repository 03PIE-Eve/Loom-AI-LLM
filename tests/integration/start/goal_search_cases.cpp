#include "goal_search_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/goal_session.hpp>
#include <QAbstractButton>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QTreeWidget>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class GoalSearch {
public:
    GoalSearch(InstalledHost& app, QDir profile, QString selected, unsigned short port)
        : host(app), root(std::move(profile)), model(std::move(selected)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            sessionListener = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        checked(host.service<GoalSessionPort>({goalSessionKey}).withService([this](GoalSessionPort& service) {
            goalListener = service.watch([this](const GoalSessionSnapshot& value) { goal = value; });
        }));
        QFile file(root.filePath("objective.txt"));
        verify(file.open(QIODevice::ReadOnly), "missing synthetic objective");
        objective = QString::fromUtf8(file.readAll());
        until([&] { return sessionListener && goalListener && state.agentAvailable && state.searchAvailable; },
              "goal search requires Session, Files, Agent and Harness");
    }

    void setupModel()
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "could not save goal model");
    }

    void modelControl(const QString& stage)
    {
        const bool first = stage == "--goal-control-start";
        const bool resume = stage == "--goal-control-resume";
        const bool reopened = stage == "--goal-control-reopen";
        if (first) {
            setupModel();
            QFile file(root.filePath("seed.txt"));
            verify(file.open(QIODevice::ReadOnly), "missing seed");
            control<QPlainTextEdit>("LoomAiComposer")->setPlainText(QString::fromUtf8(file.readAll()));
            click("LoomAiSend");
            until([&] { return state.turns.size() == 1 && !state.busy; }, "seed did not settle", 75000);
            verify(state.turns.first().answer == "49", "wrong seed answer");
        } else {
            verify(state.sessions.size() == 1, "previous conversation unavailable");
            const auto id = state.sessions.first().id;
            command({SessionAction::Select, id, {}});
            until([&] { return !state.busy && goal.sessionId == id && !goal.goalId.isEmpty(); }, "no saved goal");
            verify(goal.objective == objective && goal.roundLimit == 3 && !goal.mayPause &&
                   goal.admittedRounds == (reopened ? 2 : 1) && state.turns.size() == goal.admittedRounds + 1 &&
                   (reopened || goal.mayResume) && !visible<QAbstractButton>("LoomAiStop"), "goal replay on cold start");
            if (!resume) return;
        }
        until([&] { return goal.modelControl && goal.maySave; }, "model control missing");
        if (first) {
            control<QPlainTextEdit>("LoomAiComposer")->setPlainText("/goal");
            click("LoomAiSend");
            control<QPlainTextEdit>("LoomAiGoalObjective")->setPlainText(objective);
            control<QSpinBox>("LoomAiGoalBudget")->setValue(3);
        } else click("LoomAiGoal");
        auto* allow = control<QCheckBox>("LoomAiGoalModelControl");
        verify(!allow->isChecked(), "control permission carried over");
        allow->click();
        click(first ? "LoomAiGoalStart" : "LoomAiGoalResume");
        if (first) {
            until([&] {
                checkUi();
                return root.exists("goal-report-pending");
            }, "pause proposal missing", 95000);
            verify(state.busy && state.turns.size() == 2 && state.turns.last().running &&
                   goal.mayPause && !goal.mayResume, "proposal committed before report");
            QFile marker(root.filePath("goal-running-confirmed"));
            verify(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot confirm pending report");
        }
        until([&] {
            checkUi();
            return !state.busy && goal.admittedRounds == (first ? 1 : 2);
        }, "goal control failed to settle", 120000);
        verify((!first || goal.mayResume) && !goal.mayPause && !state.turns.last().cancelled &&
               !state.turns.last().answer.isEmpty(), "goal report missing or resumed unexpectedly");
    }

    void prepare(bool move)
    {
        setupModel();
        if (move) {
            command({SessionAction::CreateWorkspace, {}, "Separate destination"});
            destination = state.selectedWorkspaceId;
            verify(!destination.isEmpty(), "missing alternate workspace");
        }
        command({SessionAction::CreateWorkspace, {}, "Goal corpus"});
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty() && workspace != destination, "invalid goal workspace");
        command({SessionAction::SetWorkspaceRoot, workspace, QDir(root.filePath("corpus")).canonicalPath()});
        verify(state.turns.isEmpty() && state.sessions.isEmpty(), "unexpected test history");
    }

    void restore(bool completed)
    {
        verify(state.sessions.size() == 1, "wrong number of conversations after restart");
        const auto id = state.sessions.first().id;
        command({SessionAction::Select, id, {}});
        until([&] { return !state.busy && goal.sessionId == id && !goal.goalId.isEmpty(); }, "missing saved goal");
        verify(goal.objective == objective && goal.roundLimit == 2 && !goal.mayPause && goal.mayResume != completed &&
               goal.admittedRounds == (completed ? 2 : 1) && state.turns.size() == goal.admittedRounds &&
               !visible<QAbstractButton>("LoomAiAllowTool") && !visible<QAbstractButton>("LoomAiStop"),
               "a previous approval or model request resumed on restart");
        for (const auto& turn : state.turns)
            verify(!turn.running && turn.pendingActionId.isEmpty(), "historical action became actionable");
        verify(state.turns.first().cancelled && state.turns.first().answer.isEmpty(), "denied search disclosed an answer");
        if (completed) {
            verify(state.turns.last().answer.contains("63287541") && !state.turns.last().cancelled,
                   "reopened goal lost the approved report");
            host.capture("start-goal-search-reopen.png");
        }
    }

    void run(const QString& stage)
    {
        const bool approve = stage == "--goal-search-approve";
        const auto previous = goal.goalId;
        until([&] { return !goal.workspaceSearchGeneration.isEmpty() && goal.maySave &&
                           goal.workspaceId == state.selectedWorkspaceId; }, "goal search is not available");
        click("LoomAiFiles");
        auto* tree = control<QTreeWidget>("loomAiFileTree");
        QTreeWidgetItem* north = nullptr;
        until([&] {
            for (auto* row : tree->findItems("north", Qt::MatchExactly | Qt::MatchRecursive))
                if (row->data(0, Qt::UserRole).toString() == "north") north = row;
            return north != nullptr;
        }, "missing north directory");
        tree->setCurrentItem(north);
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText("/goal");
        click("LoomAiSend");
        auto* search = control<QCheckBox>("LoomAiGoalWorkspaceSearch");
        verify(!search->isChecked() && search->text().contains("north") &&
               !control<QCheckBox>("LoomAiGoalModelControl")->isChecked(), "scope or permission carried over");
        if (!approve) {
            control<QPlainTextEdit>("LoomAiGoalObjective")->setPlainText(objective);
            control<QSpinBox>("LoomAiGoalBudget")->setValue(2);
        }
        search->click();
        click(approve ? "LoomAiGoalResume" : "LoomAiGoalStart");
        until([&] {
            checkUi();
            if (state.turns.size() != (approve ? 2 : 1)) return false;
            verify(state.turns.last().running, "goal settled before requesting authorization");
            return !state.turns.last().pendingActionId.isEmpty();
        }, "no goal search approval requested", 80000);
        const auto current = state.turns.last();
        const auto summary = control<QLabel>("LoomAiToolSummary")->text();
        verify(summary.contains(current.pendingActionSummary) && current.pendingActionSummary.contains("LoomGoalSearchNeedle")
               && summary.contains(model) && summary.contains(endpoint) && !summary.contains("63287541") &&
               (!approve || (previous == goal.goalId && current.runId != state.turns.first().runId)),
               "approval does not match query, goal or endpoint");
        const auto action = QJsonDocument(QJsonObject{{"run", current.runId}, {"action", current.pendingActionId}})
                                .toJson(QJsonDocument::Compact);
        if (approve) host.capture("start-goal-search-approval.png");
        QFile marker(root.filePath(stage.mid(2) + ".json"));
        verify(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly) && marker.write(action) == action.size()
               && marker.flush(), "could not record the approval boundary");
        marker.close();
        if (stage == "--goal-search-revoke") {
            // 工作区直接退役会使在途授权失效。管理器的停用则先等当前调用结束。
            host.disableEntry("loom.ai.tool.files");
        } else if (stage == "--goal-search-wait") {
            const auto pending = host.changeEnabled("org.loom.ai.tool.files", false);
            verify(!pending.isReady() && !state.turns.last().pendingActionId.isEmpty(),
                   "manager retired Files before the search stopped");
            click("LoomAiStop");
            settled(pending);
            verify(host.activeModuleVersion("org.loom.ai.tool.files").isEmpty(), "Files still active after stop");
        } else if (stage == "--goal-search-move") command({SessionAction::Move, state.selectedId, destination});
        else click(approve ? "LoomAiAllowTool" : "LoomAiDenyTool");
        until([&] {
            if (approve) checkUi();
            return !state.busy && !state.turns.isEmpty() && !state.turns.last().running &&
                   state.turns.last().pendingActionId.isEmpty() && !goal.mayPause;
        }, "goal did not settle after the approval decision", 80000);
        const auto& saved = state.turns.last();
        verify(saved.runId == current.runId && !visible<QAbstractButton>("LoomAiAllowTool"),
               "pending approval survived settlement");
        if (approve) {
            verify(!goal.mayResume && saved.error.isEmpty() && !saved.cancelled && saved.answer.contains("63287541"),
                   "goal did not report the approved verification code");
        } else {
            verify(saved.cancelled && saved.answer.isEmpty(), "denied or revoked search produced an answer");
            if (!destination.isEmpty()) verify(state.selectedWorkspaceId == destination, "workspace move failed");
        }
        std::cout << stage.toStdString() << " settled one goal run.\n" << std::flush;
    }

private:
    template<class T> T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* view : page->findChildren<T*>(QString::fromLatin1(id)))
                if (view->isVisible()) return view;
        return nullptr;
    }

    void checkUi() const
    {
        if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
            throw std::runtime_error(error->text().toStdString());
    }

    template<class T> T* control(const char* id) const
    {
        T* result = nullptr;
        until([&] {
            checkUi();
            result = visible<T>(id);
            return result && result->isEnabled();
        }, id);
        return result;
    }

    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    void command(SessionCommand cmd)
    {
        settled(sessions.invoke([cmd](SessionPort& port) { return port.command(cmd); }));
    }

    InstalledHost& host;
    QDir root;
    QString model, endpoint, objective, destination;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    GoalSessionSnapshot goal;
    std::unique_ptr<SessionSubscription> sessionListener, goalListener;
};
}

void exerciseGoalSearch(InstalledHost& host, const QDir& packages, const QDir& workspace,
                        const QString& model, unsigned short port, const QString& stage)
{
    const bool modelControl = stage == "--goal-control-start" || stage == "--goal-control-resume" ||
                              stage == "--goal-control-inspect" || stage == "--goal-control-reopen";
    const bool fresh = stage == "--goal-control-start" || stage == "--goal-search-deny" || stage == "--goal-search-revoke" ||
                       stage == "--goal-search-wait" || stage == "--goal-search-move";
    const bool approve = stage == "--goal-search-approve";
    verify(port && !model.isEmpty() && (modelControl || fresh || approve || stage == "--goal-search-inspect" ||
           stage == "--goal-search-reopen"), "invalid goal search stage");
    if (fresh) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", QJsonObject{{"journalDir", workspace.filePath("journal")}});
    }
    for (const auto* id : {"llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials"})
        host.installed(QString("org.loom.ai.") + id);
    host.showChat();
    GoalSearch test(host, workspace, model, port);
    if (modelControl) return test.modelControl(stage);
    if (fresh) test.prepare(stage == "--goal-search-move");
    else test.restore(stage == "--goal-search-reopen");
    if (fresh || approve) test.run(stage);
}
