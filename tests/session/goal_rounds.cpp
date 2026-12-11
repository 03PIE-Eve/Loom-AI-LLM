#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;
using namespace loom_ai;
using namespace loom_ai::ports;

void check(bool passed, const char* reason)
{
    if (!passed) throw std::runtime_error(reason);
}

template<class Ready> void wait(Ready ready, const char* reason)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    check(ready(), reason);
}

template<class T> T* widget(QWidget& page, const char* name)
{
    auto* item = page.findChild<T*>(name);
    check(item, name);
    return item;
}

class Agent final : public GoalRoundPort {
public:
    explicit Agent(ModelDispatch& model) : model_(model) {}

    Task run(GoalRoundId id, pr::CancellationToken cancel, std::shared_ptr<GoalRoundReply> out) override
    {
        rounds.append(id);
        return model_.evaluate(id, cancel, std::move(out));
    }
    QVector<GoalRoundId> rounds;

private:
    ModelDispatch& model_;
};

void run()
{
    QTemporaryDir directory;
    check(directory.isValid(), "temporary history");
    std::atomic_int goalCalls(0), normalCalls(0);
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        if (request.output == ModelOutput::GoalRound) {
            const auto count = ++goalCalls;
            check(count <= 2 && request.messages.size() == 2 && request.materials.isEmpty() && request.tools.isEmpty(), "goal scope");
            const auto data = QJsonDocument::fromJson(request.messages.last().content.toUtf8()).object();
            check(data.value("objective").toString() == "Draft and verify the result.", "goal objective");
            check(data.value("round").toInt() == count, "round identity");
            const auto expected = count == 1 ? QJsonArray{} : QJsonArray{"private-first-report"};
            check(data.value("previous_reports").toArray() == expected, "durably saved previous report missing");
            return ModelResult{ModelStatus::Completed, {}, count == 1
                ? QStringLiteral(R"({"disposition":"continue","report":"private-first-report"})")
                : QStringLiteral(R"({"disposition":"complete","report":"private-final-report"})"), {}};
        }
        ++normalCalls;
        check(request.messages.size() == 1 && request.messages[0].content == "Ordinary question", "goal report leaked into direct prompt");
        return ModelResult{ModelStatus::Completed, {}, "ordinary-answer", {}};
    }, nullptr);
    auto agent = std::make_shared<Agent>(*model);
    pr::Kernel kernel(std::make_shared<pr::qt::QtScheduler>());
    auto registry = kernel.services();
    auto stage = registry.stage<GoalRoundPort>({goalRoundKey}, agent).value();
    check(stage.publish().hasValue(), "publish goal round test port");

    QString conversation;
    {
        SessionController session(directory.path(), model);
        auto page = session.createPage();
        page->resize(950, 620);
        page->show();
        session.bindTo({});
        session.goalAgent().attach(registry.find<GoalRoundPort>({goalRoundKey}).value(), {});
        auto* goal = widget<QPushButton>(*page, "loomAiGoal");
        wait([&] { return goal->isVisible() && goal->isEnabled(); }, "goal view unavailable");
        goal->click();
        widget<QPlainTextEdit>(*page, "loomAiGoalObjective")->setPlainText("Draft and verify the result.");
        widget<QSpinBox>(*page, "loomAiGoalBudget")->setValue(4);
        auto* start = widget<QPushButton>(*page, "loomAiGoalStart");
        check(start->isEnabled(), "goal start unavailable");
        start->click();
        try {
            wait([&] { return goalCalls == 2 && goal->toolTip().contains(QStringLiteral("已完成")); }, "two goal reports did not complete");
        } catch (...) {
            std::fprintf(stderr, "goal calls=%d agent rounds=%lld [%s] %s\n", int(goalCalls), static_cast<long long>(agent->rounds.size()),
                         qPrintable(goal->toolTip()), qPrintable(widget<QLabel>(*page, "loomAiStatus")->text()));
            throw;
        }
        check(agent->rounds.size() == 2 && agent->rounds[0].goalId == agent->rounds[1].goalId &&
              agent->rounds[0].runId != agent->rounds[1].runId, "wrong goal/run binding");
        auto* prompt = widget<QPlainTextEdit>(*page, "loomAiPrompt");
        prompt->setPlainText("Ordinary question");
        widget<QPushButton>(*page, "loomAiSend")->click();
        wait([&] { return normalCalls == 1 && widget<QPushButton>(*page, "loomAiStop")->isHidden(); }, "direct request did not complete");
        const auto stopped = session.stop();
        wait([&] { return stopped.isReady(); }, "goal did not drain when stopping");
        check(stopped.tryResult()->hasValue(), "history shutdown failed");
    }
    HistoryStore db(directory.path());
    const auto conversations = db.conversations();
    check(conversations.size() == 1, "goal and direct request use separate conversations");
    conversation = conversations[0].id;
    const auto stored = db.goal(conversation);
    check(stored && stored->admittedRounds == 2 && stored->status == HistoryGoalStatus::Completed, "goal did not survive reopening history");
    const auto turns = db.turns(conversation);
    check(turns.size() == 3 && turns[0].text == "private-first-report" && turns[1].text == "private-final-report" &&
          turns[2].text == "ordinary-answer", "wrong persisted reports");
}

void staleGoalConfirmationCannotStartAfterMove()
{
    QTemporaryDir directory;
    check(directory.isValid(), "temporary history for stale confirmation");
    QString conversation, destination;
    {
        HistoryStore db(directory.path());
        const auto origin = db.createWorkspace("Original workspace");
        destination = db.createWorkspace("Destination workspace");
        conversation = db.createConversation("Existing goal conversation", origin);
        db.createGoal(conversation, "Run only from the confirmed workspace", 2);
    }
    QSettings(directory.filePath("models.ini"), QSettings::IniFormat).setValue("catalog/sessionCatalogMode", "workspace");
    std::atomic_int modelCalls{0};
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest&, const Cancelled&, const TextDelta&) {
        ++modelCalls;
        return ModelResult{ModelStatus::Completed, {}, R"({"disposition":"complete","report":"unexpected"})", {}};
    }, nullptr);
    auto agent = std::make_shared<Agent>(*model);
    pr::Kernel kernel(std::make_shared<pr::qt::QtScheduler>());
    auto registry = kernel.services();
    auto stage = registry.stage<GoalRoundPort>({goalRoundKey}, agent).value();
    check(stage.publish().hasValue(), "publish goal port for stale confirmation");

    {
        SessionController session(directory.path(), model);
        auto page = session.createPage();
        page->resize(950, 620);
        page->show();
        session.bindTo({});
        session.goalAgent().attach(registry.find<GoalRoundPort>({goalRoundKey}).value(), {});
        auto& view = *static_cast<ui::WorkbenchView*>(page.get());
        auto* goal = widget<QPushButton>(view, "loomAiGoal");
        auto* sessions = widget<QTreeWidget>(view, "loomAiSessions");
        const auto selectedIn = [&](const QString& workspace) {
            const auto* row = sessions->currentItem();
            return row && row->data(0, Qt::UserRole).toString() == conversation && row->parent() &&
                   row->parent()->text(0) == workspace;
        };
        wait([&] { return goal->isEnabled() && selectedIn("Original workspace"); }, "original goal workspace did not load");
        goal->click();
        auto* resume = widget<QPushButton>(view, "loomAiGoalResume");
        check(resume->isVisible() && resume->isEnabled(), "goal resume was not available in the original workspace");

        view.moveSessionRequested(conversation, destination);
        wait([&] { return goal->isEnabled() && selectedIn("Destination workspace"); }, "catalogue did not move the selected conversation");
        check(resume->isVisible() && resume->isEnabled(), "old confirmation closed before it could be exercised");
        resume->click();
        check(!session.goalAgent().busy() && agent->rounds.isEmpty() && modelCalls == 0,
              "confirmation from the original workspace admitted a run after moving");

        const auto stopped = session.stop();
        wait([&] { return stopped.isReady(); }, "stale confirmation fixture did not stop");
        check(stopped.tryResult()->hasValue(), "stale confirmation history shutdown failed");
    }
    HistoryStore db(directory.path());
    const auto moved = db.conversation(conversation);
    const auto stored = db.goal(conversation);
    check(moved && moved->workspaceId == destination && stored && stored->admittedRounds == 0 &&
          db.turns(conversation).isEmpty() && agent->rounds.isEmpty() && modelCalls == 0,
          "stale goal confirmation mutated history or dispatched a round");
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try {
        run();
        staleGoalConfirmationCannotStartAfterMove();
    }
    catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
    return 0;
}
