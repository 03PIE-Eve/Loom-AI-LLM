#include "installed_team_text.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
const auto presetId = QStringLiteral("team-text");
const auto seedText = QStringLiteral("TEAM-PRIVATE-HISTORY-2601. Reply with the fixture acknowledgement.");
const auto seedReply = QStringLiteral("Team seed private acknowledgement.");
const auto completeText = QStringLiteral("TEAM-COMPLETE-2601. The Bluebird archive opens on Monday at 10. Rosa will check the labels.");
const auto failureText = QStringLiteral("TEAM-FAILURE-2601. The Lantern archive opens on Thursday. Jules will check the labels.");
const auto cancelText = QStringLiteral("TEAM-CANCEL-2601. The Willow archive opens on Friday. Robin will check the labels.");
const auto directText = QStringLiteral("TEAM-DIRECT-2601. Say the fixture's independent response.");
const auto directReply = QStringLiteral("Team standalone fixture response.");

void selectSession(const InstalledHost& host, const QString& id)
{
    auto* workspace = control<QComboBox>(host, "loomAiWorkspace");
    until([&] { return workspace->count() >= 2; }, "team workspaces were not loaded");
    if (workspace->currentIndex() != 0) {
        workspace->setCurrentIndex(0);
        verify(QMetaObject::invokeMethod(workspace, "activated", Qt::DirectConnection, Q_ARG(int, 0)),
               "could not select all workspaces");
    }
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    QTreeWidgetItem* selected = nullptr;
    until([&] {
        for (QTreeWidgetItemIterator item(tree); *item; ++item) {
            if ((*item)->data(0, Qt::UserRole).toString() != id) continue;
            selected = *item;
            return true;
        }
        return false;
    }, "team fixture conversation was not loaded");
    tree->setCurrentItem(selected);
    until([&] { return tree->currentItem() && tree->currentItem()->data(0, Qt::UserRole).toString() == id; },
          "team fixture conversation was not selected");
}

void activateTeam(InstalledHost& host)
{
    auto* mode = control<QComboBox>(host, "loomAiMode");
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return mode->isEnabled() && presets->findData(presetId) >= 0; }, "installed Agent did not enable team text");
    mode->setCurrentIndex(1);
    const int index = presets->findData(presetId);
    presets->setCurrentIndex(index);
    verify(index >= 0 && presets->itemText(index) == QStringLiteral("审阅并生成摘要") &&
           QMetaObject::invokeMethod(presets, "activated", Q_ARG(int, index)), "could not activate the team text composer");
    bool hasScope = false;
    for (const auto* label : host.chat()->findChildren<QLabel*>()) {
        if (label->isVisible() && label->text().contains(QStringLiteral("并行审阅和摘要，仅发送本轮输入的文字"))) {
            hasScope = true;
            break;
        }
    }
    verify(hasScope, "composer did not expose the team current-text-only scope");
}

QByteArray previewReport(InstalledHost& host, const QString& marker, const QString& screenshot)
{
    QPushButton* action = nullptr;
    until([&] {
        action = reportForAnswer(host, marker);
        return action && action->isVisible() && action->isEnabled() && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the original team Run did not expose its report", 70000);
    control<QScrollArea>(host, "loomAiTranscriptScroll")->ensureWidgetVisible(action);
    action->click();
    auto* dialog = control<QDialog>(host, "loomAiReportPreview");
    auto* body = dialog->findChild<QTextBrowser*>();
    verify(dialog->isVisible() && body && body->toPlainText().contains(QStringLiteral("审阅")) &&
           body->toPlainText().contains(QStringLiteral("摘要")), "team report is missing a role section");
    const auto report = body->toPlainText().toUtf8();
    verify(dialog->grab().save(screenshot), "could not capture the team report preview");
    dialog->reject();
    return report;
}

QString markerFor(const QString& caseId)
{
    if (caseId == "team-failure") return QStringLiteral("TEAM-SUMMARY-SURVIVED-2601");
    if (qEnvironmentVariable("LOOM_AI_TEAM_TEXT_LIVE") == "1") return QStringLiteral("审阅");
    return QStringLiteral("TEAM-REVIEW-COMPLETED-2601");
}

void recordReport(const QDir& trial, const QDir& evidence, InstalledHost& host, const QString& session)
{
    const auto bytes = previewReport(host, markerFor(session), evidence.filePath(session + ".png"));
    QSaveFile report(trial.filePath(session + "-report.txt"));
    verify(report.open(QIODevice::WriteOnly) && report.write(bytes) == bytes.size() && report.commit(),
           "could not save the original rendered team report");
}

void checkCancelled(InstalledHost& host)
{
    until([&] {
        if (control<QPushButton>(host, "loomAiStop")->isVisible()) return false;
        for (const auto* body : host.chat()->findChildren<QTextBrowser*>()) {
            if (body->toPlainText().contains(QStringLiteral("已停止")) || body->toPlainText().contains(QStringLiteral("已取消"))) return true;
        }
        for (const auto* label : host.chat()->findChildren<QLabel*>()) {
            if (label->isVisible() && (label->text().contains(QStringLiteral("已停止")) || label->text().contains(QStringLiteral("已取消")))) return true;
        }
        return false;
    }, "cancelled team Run was not visible in its original conversation");
    verify(!reportForAnswer(host, QStringLiteral("TEAM-CANCEL-REPLY-2601")), "cancelled team Run produced a model report");
}
}

void exerciseInstalledTeamText(InstalledHost& host, const QString& phase, const QString& root, const QString& screenshots)
{
    const QDir trial(root);
    const QDir evidence(screenshots);
    if (phase == "team-text-standalone") {
        selectSession(host, "team-direct");
        auto* preset = control<QComboBox>(host, "loomAiAgentPreset");
        verify(preset->findData(presetId) < 0 && !control<QComboBox>(host, "loomAiMode")->isEnabled(),
               "LLM-only host advertised an active team option");
        submit(host, directText);
        until([&] { return answersWith(host, directReply) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "LLM without Agent did not answer independently");
        host.capture(evidence.filePath("team-standalone.png"));
    } else if (phase == "team-text-reopen") {
        for (const auto& session : {QStringLiteral("team-completed"), QStringLiteral("team-failure")}) {
            selectSession(host, session);
            const auto current = previewReport(host, markerFor(session), evidence.filePath(session + "-reopened.png"));
            QFile original(trial.filePath(session + "-report.txt"));
            verify(original.open(QIODevice::ReadOnly) && original.readAll() == current, "cold reopen changed the original rendered report");
        }
        selectSession(host, "team-cancel");
        checkCancelled(host);
    } else if (phase == "team-text-completed") {
        selectSession(host, "team-completed");
        chooseMaterial(host, trial.filePath("parent-context.md"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        submit(host, seedText);
        until([&] { return answersWith(host, seedReply) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "ordinary turn did not seed the original conversation");
        chooseMaterial(host, trial.filePath("team-draft.md"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        activateTeam(host);
        verify(control<QLabel>(host, "loomAiMaterial")->text().contains("team-draft.md") &&
               !control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isVisible(), "team selection lost the local draft or exposed upload");
        host.capture(evidence.filePath("team-scope.png"));
        submit(host, completeText, true);
        recordReport(trial, evidence, host, "team-completed");
    } else if (phase == "team-text-failure") {
        selectSession(host, "team-failure");
        activateTeam(host);
        submit(host, failureText, true);
        recordReport(trial, evidence, host, "team-failure");
    } else if (phase == "team-text-cancel") {
        selectSession(host, "team-cancel");
        activateTeam(host);
        submit(host, cancelText, true);
        auto* stop = control<QPushButton>(host, "loomAiStop");
        until([&] { return stop->isVisible() && QFileInfo::exists(trial.filePath("team-text-cancel-held")); },
              "team cancellation never reached two concurrently held model requests", 20000);
        stop->click();
        checkCancelled(host);
        host.capture(evidence.filePath("team-cancelled.png"));
    } else {
        verify(false, "unknown team-text installed phase");
    }
}
