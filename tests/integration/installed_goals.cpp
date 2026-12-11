#include "installed_goals.hpp"
#include "installed_chat.hpp"
#include "installed_files.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <loom_ai/conversation_goal.hpp>
#include <loom_ai/workspace_search_tool.hpp>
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

namespace {
const auto searchWorkspace = QStringLiteral("Goal search verification");
const auto searchMoveDestination = QStringLiteral("Goal search move destination");
const auto searchQuery = QStringLiteral("LoomGoalSearchNeedle");
const auto searchCode = QStringLiteral("63287541");

bool hasSearchScope(QWidget& view, bool includesQuery)
{
    const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    const auto labels = view.findChildren<QLabel*>();
    return !endpoint.isEmpty() && std::any_of(labels.cbegin(), labels.cend(), [&](const auto* label) {
        return label->text().contains("north") && label->text().contains(endpoint) && label->text().contains(model) &&
               (!includesQuery || label->text().contains(searchQuery));
    });
}

QVector<QJsonObject> searchReceipts(const QDir& input)
{
    const QDir journal(input.filePath("journal"));
    QVector<QJsonObject> receipts;
    for (const auto& name : journal.entryList({"*.json"}, QDir::Files)) {
        QFile file(journal.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto row = QJsonDocument::fromJson(file.readAll()).object();
        if (row.value("name") == QString::fromLatin1(loom_ai::ports::workspaceSearchToolName)) receipts.append(row);
    }
    return receipts;
}

void writeMarker(const QDir& input, const QString& name, const QString& value)
{
    QSaveFile marker(input.filePath(name));
    const auto bytes = value.toUtf8();
    verify(marker.open(QIODevice::WriteOnly) && marker.write(bytes) == bytes.size() && marker.commit(),
           "could not record the exact approval shown in the installed UI");
}

void verifySearchResult(InstalledHost& host)
{
    latestReport(host);
    until([&] { return host.chat()->findChild<QPushButton*>("loomAiOpenWorkspaceSearchResults") != nullptr; },
          "a goal report did not expose its sealed search record");
    auto* result = control<QPushButton>(host, "loomAiOpenWorkspaceSearchResults");
    verify(result->isVisible() && result->isEnabled(), "goal search record could not be opened");
    result->click();
    until([&] { return host.chat()->findChild<QListWidget*>("loomAiWorkspaceSearchResultRows") != nullptr; },
          "goal search did not reopen the verified match list");
    auto* hits = control<QListWidget>(host, "loomAiWorkspaceSearchResultRows");
    verify(hits->isVisible() && hits->count() == 1 && hits->item(0)->text() == QStringLiteral("north/entry.md · 第 3 行"),
           "the goal result did not contain exactly the approved north hit");
    hits->setCurrentRow(0);
    control<QPushButton>(host, "loomAiOpenWorkspaceSearchMatch")->click();
    until([&] { return control<QPlainTextEdit>(host, "loomAiFilePreview")->toPlainText().contains(searchCode); },
          "the verified goal search hit could not open its original file");
}
}

void seedInstalledGoalWorkspaceSearch(InstalledHost& host)
{
    createInstalledWorkspace(host, searchWorkspace);
    seedInstalledGoal(host);
}

void exerciseInstalledGoalWorkspaceSearch(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    const QDir input(trial);
    const QDir output(evidence);
    const auto objective = fixtureText(input, "objective.txt");
    const bool inspect = phase == "goal-workspace-search-inspect";
    const bool resume = phase == "goal-workspace-search-resume";
    const bool deny = phase == "goal-workspace-search-deny";
    const bool revoke = phase == "goal-workspace-search-revoke";
    const bool move = phase == "goal-workspace-search-move";
    const bool starts = !inspect && !resume;
    const QString progress = resume ? "2/3" : "1/3";

    if (move) createInstalledWorkspace(host, searchMoveDestination);
    selectInstalledWorkspace(host, searchWorkspace);
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "goal search did not preserve the named workspace conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    openInstalledFilePanel(host);
    if (starts) chooseInstalledWorkspaceRoot(host, input.filePath("records"));
    auto* goal = control<QPushButton>(host, "loomAiGoal");
    until([&] { return goal->isVisible() && goal->isEnabled(); }, "goal search entry is unavailable");

    if (!starts) {
        until([&] { return goal->text().contains("1/3") &&
                          answersWith(host, fixtureText(input, "first-report.txt")) == 1; },
              "cold open lost the original goal search report");
        verifySearchResult(host);
        if (inspect) {
            quietInterval();
            host.capture(output.filePath("goal-workspace-search-cold.png"));
            return;
        }
    }

    selectInstalledFile(host, "north");
    auto* dialog = openGoal(host, false);
    verifyScope(host, *dialog, true);
    auto* search = control<QCheckBox>(host, "loomAiGoalWorkspaceSearch");
    verify(search->isVisible() && search->isEnabled(), "goal confirmation did not offer workspace search");
    search->setChecked(true);
    verify(search->text().contains("north") || hasSearchScope(*dialog, false),
           "goal confirmation did not show the selected north directory");
    QPushButton* action = nullptr;
    if (starts) {
        control<QPlainTextEdit>(host, "loomAiGoalObjective")->setPlainText(objective);
        control<QSpinBox>(host, "loomAiGoalBudget")->setValue(3);
        action = control<QPushButton>(host, "loomAiGoalStart");
    } else {
        verify(control<QPlainTextEdit>(host, "loomAiGoalObjective")->toPlainText() == objective,
               "resuming search lost the original goal objective");
        action = control<QPushButton>(host, "loomAiGoalResume");
    }
    verify(action->isVisible() && action->isEnabled(), "goal workspace search could not be authorized");
    action->click();

    auto* approval = control<QFrame>(host, "loomAiApproval");
    const auto checkWire = [&] {
        verify(!QFile::exists(input.filePath("goal-search-wire-error")), "goal search wire audit rejected the model traffic");
    };
    QJsonObject pending;
    until([&] {
        checkWire();
        if (!approval->isVisible()) return false;
        const auto receipts = searchReceipts(input);
        const auto row = std::find_if(receipts.cbegin(), receipts.cend(), [](const auto& receipt) {
            return receipt.value("status") == "awaiting";
        });
        if (row == receipts.cend()) return false;
        pending = *row;
        return true;
    }, "the goal did not display a Harness-backed search proposal", 90000);
    verify(!pending.value("harnessApproved").toBool() && !pending.value("ownerCheckout").toBool() &&
           !pending.contains("resultSha256") && hasSearchScope(*approval, true),
           "a pending goal search crossed its approval boundary or lost its scope");

    if (move) {
        auto* current = sessions->currentItem();
        verify(current != nullptr, "the approval lost its selected conversation");
        const auto conversation = current->data(0, Qt::UserRole).toString();
        const auto original = current->data(0, Qt::UserRole + 4).toString();
        auto* workspaces = control<QComboBox>(host, "loomAiWorkspace");
        const auto destination = workspaces->itemData(workspaces->findText(searchMoveDestination)).toString();
        const auto run = pending.value("run").toString();
        const auto call = pending.value("wireCallId").toString();
        verify(!conversation.isEmpty() && !original.isEmpty() && !destination.isEmpty() && original != destination &&
               !run.isEmpty() && !call.isEmpty(), "the move did not capture the pending approval and both workspace identities");
        writeMarker(input, "move-owner.json", QString::fromUtf8(QJsonDocument(QJsonObject{
            {"conversation", conversation}, {"run", run}, {"original", original}, {"destination", destination},
        }).toJson(QJsonDocument::Compact)));
        writeMarker(input, "allow-pressed", call);

        // Queue both real UI commands before the event loop can deliver the durable approval.
        control<QPushButton>(host, "loomAiAllow")->click();
        verify(QMetaObject::invokeMethod(host.chat(), "moveSessionRequested", Qt::DirectConnection,
                                        Q_ARG(QString, conversation), Q_ARG(QString, destination)),
               "could not move the conversation in the same approval callback stack");
        until([&] {
            checkWire();
            const auto receipts = searchReceipts(input);
            return std::any_of(receipts.cbegin(), receipts.cend(), [&](const auto& receipt) {
                return receipt.value("run") == run && receipt.value("status") != "awaiting";
            });
        }, "moving the conversation did not settle its pending Harness search");
        selectInstalledWorkspace(host, searchMoveDestination);
        until([&] { return sessions->topLevelItemCount() == 1 &&
                           sessions->topLevelItem(0)->data(0, Qt::UserRole).toString() == conversation; },
              "the same conversation did not appear in its destination workspace");
        sessions->setCurrentItem(sessions->topLevelItem(0));
        until([&] { return approval->isHidden() && goal->text().contains(progress) &&
                           goal->toolTip().contains(QStringLiteral("工作区已变更")) &&
                           control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "the moved goal did not show its revoked scope after cancellation");
        quietInterval();
        return;
    }

    if (deny || revoke) {
        const auto pendingAction = pending.value("action").toString();
        const auto pendingRun = pending.value("run").toString();
        verify(!pendingAction.isEmpty() && !pendingRun.isEmpty(), "the pending search did not have a Run and action identity");
        if (deny) {
            control<QPushButton>(host, "loomAiDeny")->click();
        } else {
            host.setEnabled(QStringLiteral("org.loom.ai.tool.files"), false);
            until([&] { return !host.published<loom_ai::ports::WorkspaceSearchToolPort>(loom_ai::ports::workspaceSearchToolKey); },
                  "retiring Files did not retire its Harness search tool");
            const auto approvalId = pendingRun + '/' + pendingAction;
            verify(QMetaObject::invokeMethod(host.chat(), "approvalRequested", Q_ARG(QString, approvalId), Q_ARG(bool, true)),
                   "could not exercise an approval from the revoked goal UI");
        }
        until([&] {
            checkWire();
            return approval->isHidden() && goal->text().contains(progress) &&
                   goal->toolTip().contains(QStringLiteral("暂停")) && control<QPushButton>(host, "loomAiStop")->isHidden();
        }, "the refused goal did not pause and clear its approval");
        quietInterval();
        return;
    }

    selectInstalledFile(host, "south");
    verify(hasSearchScope(*approval, true), "browsing another directory changed the frozen goal search authorization");
    const auto approvalId = pending.value("wireCallId").toString();
    verify(!approvalId.isEmpty(), "the goal search approval omitted its original model call ID");
    if (!resume) host.capture(output.filePath("goal-workspace-search-approval.png"));
    writeMarker(input, resume ? "resume-allow-pressed" : "allow-pressed", approvalId);
    control<QPushButton>(host, "loomAiAllow")->click();
    const auto reportFile = resume ? "second-report.txt" : "first-report.txt";
    until([&] {
        checkWire();
        const auto status = goal->toolTip();
        return QFile::exists(input.filePath(reportFile)) && goal->text().contains(progress) &&
               (status.contains(QStringLiteral("目标已完成")) || status.contains(QStringLiteral("模型提议暂停")) ||
                status.contains(QStringLiteral("目标受阻")));
    }, "the approved goal search did not settle and publish its report", 110000);
    const auto text = fixtureText(input, reportFile);
    const auto copies = resume && text == fixtureText(input, "first-report.txt") ? 2 : 1;
    until([&] { return answersWith(host, text) == copies; }, "the installed UI lost a committed goal search report");
    verify(approval->isHidden(), "approval remained open after the goal report settled");
    quietInterval();
    if (!resume) verifySearchResult(host);
    host.capture(output.filePath(resume ? "goal-workspace-search-resumed.png" : "goal-workspace-search-result.png"));
}
