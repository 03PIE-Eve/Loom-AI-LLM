#include "installed_goals.hpp"
#include "installed_chat.hpp"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <loom_ai/conversation_goal.hpp>
#include <algorithm>

namespace {
QString fixtureText(const QDir& trial, const QString& name)
{
    QFile file(trial.filePath(name));
    verify(file.open(QIODevice::ReadOnly), "missing controlled goal test input or report");
    return QString::fromUtf8(file.readAll()).trimmed();
}

void quietInterval()
{
    QElapsedTimer timer;
    timer.start();
    until([&] { return timer.elapsed() >= 500; }, "could not observe a quiet goal interval");
}

QDialog* openGoal(InstalledHost& host, bool viaCommand)
{
    if (viaCommand) {
        auto* editor = control<QPlainTextEdit>(host, "loomAiPrompt");
        host.chat()->window()->activateWindow();
        editor->setFocus();
        QApplication::processEvents();
        editor->insertPlainText("/goal");
        auto* menu = control<QListWidget>(host, "loomAiComposerMenu");
        verify(menu->isVisible() && menu->count() == 1 && menu->item(0)->data(Qt::UserRole) == "goal",
               "the slash menu did not offer the available goal command");
        QKeyEvent accept(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &accept);
    } else {
        control<QPushButton>(host, "loomAiGoal")->click();
    }
    auto* dialog = control<QDialog>(host, "loomAiGoalDialog");
    verify(dialog->isVisible(), "goal dialog did not open");
    return dialog;
}

void verifyScope(const InstalledHost& host, const QDialog& dialog, bool modelPause = false)
{
    const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    const auto labels = dialog.findChildren<QLabel*>();
    const auto hasScope = std::any_of(labels.cbegin(), labels.cend(), [&](const auto* label) {
        return label->text().contains(endpoint) && label->text().contains(model) && label->text().contains(QStringLiteral("报告"));
    });
    verify(!endpoint.isEmpty() && hasScope, "goal confirmation did not identify its model, endpoint and reports scope");
    const auto hasModelPause = std::any_of(labels.cbegin(), labels.cend(), [](const auto* label) {
        return label->text().contains(QStringLiteral("模型可以读取当前会话目标并提议暂停"));
    });
    verify(hasModelPause == modelPause, "goal confirmation did not reflect the model's expected pause authority");
    verify(control<QPushButton>(host, "loomAiGoal")->isVisible(), "goal entry disappeared during confirmation");
}

void expectSettled(InstalledHost& host, const QDir& trial, int ordinal)
{
    auto* goal = control<QPushButton>(host, "loomAiGoal");
    const auto progress = QStringLiteral("%1/3").arg(ordinal);
    until([&] { return goal->toolTip().contains(QStringLiteral("目标已完成")) ||
                      goal->toolTip().contains(QStringLiteral("失败")) || goal->toolTip().contains(QStringLiteral("受阻")); },
          "goal did not settle after the expected number of work rounds", 85000);
    verify(goal->toolTip().contains(QStringLiteral("目标已完成")) && goal->text().contains(progress),
           "goal ended before successfully completing the expected work rounds");
    const auto first = fixtureText(trial, "first-report.txt");
    verify(answersWith(host, first) == 2, "both completed goal reports were not shown in the same conversation");
    quietInterval();
}

void latestReport(InstalledHost& host)
{
    auto* scroll = control<QScrollArea>(host, "loomAiTranscriptScroll")->verticalScrollBar();
    scroll->setValue(scroll->maximum());
    QApplication::processEvents();
}
}

void seedInstalledGoal(InstalledHost& host)
{
    verify(!control<QPushButton>(host, "loomAiGoal")->isVisible(), "LLM without the goal Agent advertised goal actions");
    submit(host, "Reply with exactly 49. Do not repeat the unrelated marker GOAL_PRIVATE_SEED.");
    until([&] { return answersWith(host, "49") == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
          "standalone direct Q&A did not complete", 65000);
}

void exerciseInstalledGoal(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    const QDir input(trial);
    const QDir output(evidence);
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "goal suite did not preserve exactly one conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    auto* goal = control<QPushButton>(host, "loomAiGoal");
    until([&] { return goal->isVisible(); }, "Agent alone did not register the goal entry");
    const bool starts = phase == "goal-complete" || phase == "goal-crash";
    const auto objective = fixtureText(input, "objective.txt");
    if (starts) {
        auto* dialog = openGoal(host, true);
        verifyScope(host, *dialog);
        control<QPlainTextEdit>(host, "loomAiGoalObjective")->setPlainText(objective);
        control<QSpinBox>(host, "loomAiGoalBudget")->setValue(3);
        auto* start = control<QPushButton>(host, "loomAiGoalStart");
        verify(start->isVisible() && start->isEnabled(), "authorized goal could not be started");
        if (phase == "goal-complete")
            verify(dialog->grab().save(output.filePath("goal-authorize.png")), "could not capture goal authorization dialog");
        start->click();
        if (phase == "goal-crash") {
            until([] { return false; }, "goal crash controller failed to interrupt the held second model response", 170000);
            return;
        }
        expectSettled(host, input, 2);
        latestReport(host);
        host.capture(output.filePath("goal-completed.png"));
        submit(host, "What is three times eight? Answer with digits only.");
        until([&] { return answersWith(host, "24") == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "ordinary direct follow-up was no longer available", 65000);
        return;
    }

    until([&] { return goal->text().contains("2/3") && goal->toolTip().contains(QStringLiteral("已中断")) &&
                      answersWith(host, fixtureText(input, "first-report.txt")) == 1; },
          "cold open lost the interrupted goal, counted round or first report");
    auto* dialog = openGoal(host, false);
    verifyScope(host, *dialog);
    auto* resume = control<QPushButton>(host, "loomAiGoalResume");
    verify(resume->isVisible() && resume->isEnabled() &&
           control<QPlainTextEdit>(host, "loomAiGoalObjective")->toPlainText() == objective,
           "cold reopen did not offer the original goal for explicit resumption");
    quietInterval();
    if (phase == "goal-inspect") {
        verify(dialog->grab().save(output.filePath("goal-resume-confirm.png")), "could not capture goal resume dialog");
        host.capture(output.filePath("goal-interrupted.png"));
        dialog->reject();
        return;
    }
    resume->click();
    expectSettled(host, input, 3);
    latestReport(host);
    host.capture(output.filePath("goal-resumed.png"));
}

void exerciseInstalledGoalControl(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    const QDir input(trial);
    const QDir output(evidence);
    const auto objective = fixtureText(input, "objective.txt");
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "goal control did not preserve a single conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    auto* goal = control<QPushButton>(host, "loomAiGoal");
    until([&] { return goal->isVisible() && goal->isEnabled(); }, "goal control entry is unavailable");

    const bool starts = phase == "goal-control-start";
    if (starts) {
        auto* dialog = openGoal(host, true);
        verifyScope(host, *dialog, true);
        control<QPlainTextEdit>(host, "loomAiGoalObjective")->setPlainText(objective);
        control<QSpinBox>(host, "loomAiGoalBudget")->setValue(3);
        auto* start = control<QPushButton>(host, "loomAiGoalStart");
        verify(start->isVisible() && start->isEnabled(), "the selected goal authority could not be approved");
        verify(dialog->grab().save(output.filePath("goal-control-authorize.png")), "could not capture goal control authorization");
        start->click();
        until([&] { return QFile::exists(input.filePath("goal-report-pending")); },
              "the model did not ask for its final report after the pause receipt", 105000);
        verify(goal->text().contains("1/3") && goal->toolTip().contains(QStringLiteral("正在执行目标")) &&
               answersWith(host, fixtureText(input, "expected-first-report.txt")) == 0,
               "a provisional model pause took effect before the report was received");
        QFile confirmation(input.filePath("goal-running-confirmed"));
        verify(confirmation.open(QIODevice::WriteOnly), "could not release the held goal report");
        confirmation.close();
    }

    until([&] { return goal->text().contains("1/3") && goal->toolTip().contains(QStringLiteral("模型提议暂停")); },
          "the goal did not pause after committing its first report", 110000);
    const auto first = fixtureText(input, "first-report.txt");
    until([&] { return answersWith(host, first) == 1; }, "the first goal report was not visible exactly once");
    verify(control<QFrame>(host, "loomAiApproval")->isHidden(), "goal tools requested an out-of-scope workspace approval");
    quietInterval();
    latestReport(host);
    if (starts) {
        host.capture(output.filePath("goal-control-paused.png"));
        return;
    }

    auto* dialog = openGoal(host, false);
    verifyScope(host, *dialog, true);
    auto* resume = control<QPushButton>(host, "loomAiGoalResume");
    verify(resume->isVisible() && resume->isEnabled() &&
           control<QPlainTextEdit>(host, "loomAiGoalObjective")->toPlainText() == objective,
           "cold open did not restore the goal and the explicit resume action");
    if (phase == "goal-control-inspect") {
        verify(dialog->grab().save(output.filePath("goal-control-resume-confirm.png")), "could not capture the resume authorization");
        quietInterval();
        dialog->reject();
        return;
    }

    resume->click();
    until([&] { return goal->text().contains("2/3") && (goal->toolTip().contains(QStringLiteral("目标已完成")) ||
                      goal->toolTip().contains(QStringLiteral("模型提议暂停"))); },
          "the explicitly resumed goal did not settle with a report on its fresh round", 85000);
    const auto second = fixtureText(input, "second-report.txt");
    until([&] {
        return first == second ? answersWith(host, first) == 2 : answersWith(host, first) == 1 && answersWith(host, second) == 1;
    },
          "the resumed goal did not display both reports in its original conversation");
    quietInterval();
    latestReport(host);
    host.capture(output.filePath("goal-control-resumed.png"));
}
