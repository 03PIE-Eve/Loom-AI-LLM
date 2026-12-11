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
#ifdef LOOM_AI_TEST_TEAM_RETIREMENT
#include <loom_ai/team_text.hpp>
#include <QHash>
#include <QTimer>
#endif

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

#ifdef LOOM_AI_TEST_TEAM_RETIREMENT
namespace {
const auto lateReviewer = QStringLiteral("TEAM-LATE-REVIEWER-POISON-2601");
const auto survivingSummary = QStringLiteral("TEAM-SUMMARY-SAVED-BEFORE-STOP-2601");

const QHash<QString, QString> retirementPrompts{
    {QStringLiteral("team-retirement-stop"), QStringLiteral("TEAM-STOP-PARTIAL-2601. The Orchard archive opens on Monday. Pat will label the boxes.")},
    {QStringLiteral("team-retirement-agent"), QStringLiteral("TEAM-AGENT-RETIRE-2601. The Market archive opens on Tuesday. Lee will label the boxes.")},
    {QStringLiteral("team-retirement-llm"), QStringLiteral("TEAM-LLM-RETIRE-2601. The Viaduct archive opens on Wednesday. Sam will label the boxes.")},
};

bool publishRetirementMarker(const QDir& trial, const QString& session)
{
    QSaveFile marker(trial.filePath(session + "-withdrawn"));
    return marker.open(QIODevice::WriteOnly) && marker.write("withdrawn\n") == 10 && marker.commit();
}

void toggleActiveProvider(InstalledHost& host, const QDir& trial, const QString& phase)
{
    using namespace loom_ai::ports;
    const bool gateway = phase == "team-retirement-llm";
    const auto module = gateway ? QStringLiteral("org.loom.ai.llm") : QStringLiteral("org.loom.ai.agent");
    auto available = [&] { return gateway ? host.published<TeamTextModelPort>(teamTextModelKey) : host.published<TeamTextPort>(teamTextKey); };
    verify(available(), "the provider to be retired was not mounted");
    bool marked = false;
    auto signalWithdrawal = [&] {
        if (!marked && !available()) marked = publishRetirementMarker(trial, phase);
    };
    // setEnabled pumps Qt events until the runtime stops. Mark withdrawal as
    // soon as its real port disappears, even if a transport is still draining.
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, &watch, signalWithdrawal);
    watch.start(5);
    host.setEnabled(module, false);
    watch.stop();
    signalWithdrawal();
    verify(marked && !available(), "disabling the installed provider did not withdraw its team port");
    if (gateway) verify(!host.chat(), "disabling LLM left the chat page attached to the retired gateway");
    host.setEnabled(module, true);
    if (gateway) host.showChat();
    until([&] { return available() && host.published<TeamTextPort>(teamTextKey) && host.chat(); },
          "re-enabling the installed provider did not restore both team ports");
}

QByteArray savedRetirementReport(InstalledHost& host, const QDir& evidence, const QString& session, bool reopen)
{
    const auto locate = qEnvironmentVariable("LOOM_AI_TEAM_RETIREMENT_LIVE") == "1" && session == "team-retirement-stop"
        ? QStringLiteral("摘要") : survivingSummary;
    const auto report = previewReport(host, locate, evidence.filePath(session + (reopen ? "-reopened.png" : ".png")));
    verify(!report.contains(lateReviewer.toUtf8()) && !reportForAnswer(host, lateReviewer),
           "a late reviewer reply reached the saved report");
    return report;
}
}

void exerciseInstalledTeamRetirement(InstalledHost& host, const QString& phase, const QString& root, const QString& screenshots)
{
    const QDir trial(root);
    const QDir evidence(screenshots);
    if (phase == "team-retirement-reopen") {
        const QStringList sessions{"team-retirement-stop", "team-retirement-agent", "team-retirement-llm"};
        for (const auto& session : sessions) {
            selectSession(host, session);
            const auto reopened = savedRetirementReport(host, evidence, session, true);
            QFile original(trial.filePath(session + "-report.txt"));
            verify(original.open(QIODevice::ReadOnly) && original.readAll() == reopened,
                   "cold reopen changed the team report after stopping or retiring a provider");
        }
        return;
    }
    verify(retirementPrompts.contains(phase), "unknown installed team retirement phase");
    selectSession(host, phase);
    activateTeam(host);
    submit(host, retirementPrompts.value(phase), true);
    auto* stop = control<QPushButton>(host, "loomAiStop");
    until([&] { return stop->isVisible() && QFileInfo::exists(trial.filePath(phase + "-reviewer-held")); },
          "did not reach the held reviewer after the summary was durably saved", 70000);
    if (phase == "team-retirement-stop") {
        stop->click();
        verify(publishRetirementMarker(trial, phase), "could not notify the proxy after Stop");
    } else {
        toggleActiveProvider(host, trial, phase);
        selectSession(host, phase);
    }
    const auto report = savedRetirementReport(host, evidence, phase, false);
    QSaveFile original(trial.filePath(phase + "-report.txt"));
    verify(original.open(QIODevice::WriteOnly) && original.write(report) == report.size() && original.commit(),
           "could not save the original partial team report after provider retirement");
}
#endif
