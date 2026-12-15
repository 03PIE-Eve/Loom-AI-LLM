#include "goal_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/goal_session.hpp>
#include <loom_ai/title_session.hpp>
#include <QAbstractButton>
#include <QAction>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSpinBox>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class GoalCases {
public:
    explicit GoalCases(InstalledHost& app)
        : host(app), sessions(app.service<SessionPort>({sessionKey})), titles(app.service<TitleSessionPort>({titleSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            sessionListener = service.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        checked(host.service<GoalSessionPort>({goalSessionKey}).withService([this](GoalSessionPort& service) {
            goalListener = service.watch([this](const GoalSessionSnapshot& next) { goal = next; });
        }));
        verify(sessionListener && goalListener, "missing session or goal subscription");
    }

    void exercise(const QDir& workspace)
    {
        const auto original = state.selectedId;
        verify(!original.isEmpty() && !autoTitle(), "automatic title must default to off");
        command(SessionAction::Select);
        send("/direct");
        click("LoomAiSessionsToggle");
        toggleTitle(false);
        toggleTitle(true);
        click("LoomAiSessionsToggle");
        send("合成测试。春季读书会的活动地点在图书馆一楼，活动时间是周六上午十点。请仅回复活动地点。");
        wait([&] { return state.turns.size() == 1; }, "missing title source turn");
        const auto fallback = title();
        wait([&] { return !state.busy && !title().isEmpty() && title() != fallback; },
             "first direct question did not get a generated title", 75000);
        const auto generated = title();
        verify(!fallback.isEmpty() && generated.size() <= 64 && !state.turns.first().agent &&
               !state.turns.first().answer.isEmpty(), "invalid automatic title or first reply");
        std::cout << "Declined then enabled automatic titles and received a generated title.\n" << std::flush;

        wait([&] { return goal.sessionId == state.selectedId && goal.maySave; }, "goal execution unavailable");
        send("/goal");
        const QString objective = "计算 19 加 23，报告只写结果数字，给出答案后目标即完成。";
        control<QPlainTextEdit>("LoomAiGoalObjective")->setPlainText(objective);
        control<QSpinBox>("LoomAiGoalBudget")->setValue(2);
        click("LoomAiGoalStart");
        wait([&] { return goal.mayPause && !visible<QDialog>("LoomAiGoalDialog"); }, "no live goal to pause");
        const auto id = goal.goalId;
        click("LoomAiGoal");
        click("LoomAiGoalPause");
        wait([&] { return !state.busy && goal.mayResume && !visible<QDialog>("LoomAiGoalDialog"); },
             "goal did not pause");
        verify(state.turns.size() == 2 && state.turns.last().cancelled && goal.admittedRounds == 1 &&
               goal.roundLimit == 2 && !id.isEmpty(), "pause did not preserve the consumed round");
        click("LoomAiGoal");
        click("LoomAiGoalResume");
        wait([&] { return goal.admittedRounds == 2 && !state.busy && goal.mayClear; }, "goal did not resume", 75000);
        verify(goal.goalId == id && goal.objective == objective && !goal.mayResume && !goal.mayPause &&
               state.turns.size() == 3 && !state.turns.last().cancelled && state.turns.last().answer.contains("42") &&
               title() == generated, "resumed goal lost its identity, title or answer");

        QFile file(workspace.filePath("expected-goal.json"));
        const auto bytes = QJsonDocument(receipt()).toJson(QJsonDocument::Compact);
        verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size() && file.flush(),
               "cannot record the expected goal state");
        command(SessionAction::Archive, state.selectedId);
        command(SessionAction::Select, original);
        send("/agent");
        std::cout << "Paused and resumed the goal within a two-round budget.\n" << std::flush;
    }

    void reopen(const QDir& workspace)
    {
        QFile file(workspace.filePath("expected-goal.json"));
        verify(file.open(QIODevice::ReadOnly), "missing expected goal state");
        const auto expected = QJsonDocument::fromJson(file.readAll()).object();
        const auto id = expected.value("session").toString();
        verify(!id.isEmpty() && autoTitle(), "title preference did not survive a new process");
        command(SessionAction::Restore, id);
        command(SessionAction::Select, id);
        wait([&] { return goal.sessionId == id && !state.busy; }, "goal did not reopen");
        verify(receipt() == expected && !goal.mayPause && !goal.mayResume && !visible<QAbstractButton>("LoomAiStop"),
               "reopening replayed the run or changed its goal, report or title");
        click("LoomAiGoal");
        verify(control<QPlainTextEdit>("LoomAiGoalObjective")->toPlainText() == goal.objective &&
               visible<QSpinBox>("LoomAiGoalBudget") && visible<QSpinBox>("LoomAiGoalBudget")->value() == goal.roundLimit,
               "reopened goal UI lost its objective or budget");
        verify(control<QDialog>("LoomAiGoalDialog")->grab().save("start-goal-reopen.png"), "cannot capture reopened goal");
        click("LoomAiGoalClear");
        wait([&] { return goal.goalId.isEmpty() && !visible<QAbstractButton>("LoomAiGoal"); }, "goal was not cleared");
        verify(receipt().value("turns") == expected.value("turns"), "clearing the goal removed a saved report");
        std::cout << "New process reopened the same goal and title, then cleared only the goal.\n" << std::flush;
    }

private:
    void command(SessionAction action, QString id = {})
    {
        settled(sessions.invoke([action, id](SessionPort& service) { return service.command({action, id, {}}); }));
    }

    QString title() const
    {
        for (const auto& row : state.sessions) if (row.id == state.selectedId) return row.title;
        return {};
    }

    QJsonObject receipt() const
    {
        QJsonArray turns;
        for (const auto& turn : state.turns)
            turns.append(QJsonObject{{"run", turn.runId}, {"answer", turn.answer}, {"cancelled", turn.cancelled}});
        return {{"session", state.selectedId}, {"title", title()}, {"id", goal.goalId}, {"status", goal.status},
                {"revision", QString::number(goal.revision)}, {"objective", goal.objective}, {"limit", goal.roundLimit},
                {"rounds", goal.admittedRounds}, {"turns", turns}};
    }

    template<class T>
    T* visible(const char* name) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
                if (item->isVisible()) return item;
        return nullptr;
    }

    void wait(const std::function<bool()>& ready, const char* message, int timeout = 10000) const
    {
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            if (!state.turns.isEmpty() && !state.turns.last().error.isEmpty())
                throw std::runtime_error(state.turns.last().error.toStdString());
            return ready();
        }, message, timeout);
    }

    template<class T>
    T* control(const char* id) const
    {
        T* found = nullptr;
        wait([&] { found = visible<T>(id); return found && found->isEnabled(); }, id);
        return found;
    }

    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    void send(const QString& text) const
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }

    bool autoTitle() const
    {
        bool enabled = false;
        checked(titles.withService([&](TitleSessionPort& service) { enabled = service.autoTitle(); }));
        return enabled;
    }

    void toggleTitle(bool consent)
    {
        click("LoomAiSessionMenu");
        QAction* action = nullptr;
        QMenu* popup = nullptr;
        wait([&] {
            for (auto* menu : host.chat()->findChildren<QMenu*>()) {
                if (!menu->isVisible()) continue;
                if (auto* item = menu->findChild<QAction*>("LoomAiAutoTitle")) {
                    popup = menu;
                    action = item;
                    return true;
                }
            }
            return false;
        }, "missing automatic title menu action");
        verify(!action->isChecked() && action->isEnabled(), "unexpected title preference");
        action->trigger();
        popup->close();
        const QPointer<QDialog> prompt = control<QDialog>("LoomAiTitleConsent");
        verify(!autoTitle(), "automatic title enabled before consent");
        click(consent ? "LoomAiApprove" : "LoomAiReject");
        wait([&] { return !prompt && autoTitle() == consent; },
             "title preference did not follow consent");
    }

    InstalledHost& host;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<TitleSessionPort> titles;
    SessionSnapshot state;
    GoalSessionSnapshot goal;
    std::unique_ptr<SessionSubscription> sessionListener, goalListener;
};
}

void exerciseGoals(InstalledHost& host, const QDir& workspace)
{
    GoalCases(host).exercise(workspace);
}

void verifyGoalsReopened(InstalledHost& host, const QDir& workspace)
{
    GoalCases(host).reopen(workspace);
}
