#include "installed_team_text.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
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
const auto partialText = QStringLiteral("TEAM-PARTIAL-2601. The Orchard archive opens on Tuesday. Pat will check the labels.");
const auto directText = QStringLiteral("TEAM-DIRECT-2601. Say the fixture's independent response.");
const auto directReply = QStringLiteral("Team standalone fixture response.");
const auto reviewerTitle = QStringLiteral("文字审阅");
const auto summaryTitle = QStringLiteral("结构化摘要");
const auto reviewerMember = QStringLiteral("Text reviewer");
const auto summaryMember = QStringLiteral("Text summarizer");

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
    if (caseId == "team-partial") return QStringLiteral("TEAM-SUMMARY-BEFORE-STOP-2601");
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

QString roleTitle(const QJsonObject& role)
{
    return role.value("role").toString() == QStringLiteral("reviewer") ? QStringLiteral("文字审阅") : QStringLiteral("结构化摘要");
}

void openRoleFromCatalog(InstalledHost& host, const char* anchor, const QString& title)
{
    auto* button = control<QPushButton>(host, anchor);
    verify(button->isVisible() && button->isEnabled(), "the parent or child catalog was unavailable");
    button->click();
    auto* menu = control<QMenu>(host, "loomAiDelegatedReviewCatalog");
    verify(menu->isVisible() && menu->actions().size() == 2, "the active conversation catalog must list its two roles");
    for (auto* action : menu->actions()) {
        if (!action->text().contains(title)) continue;
        action->trigger();
        return;
    }
    verify(false, "the selected role was missing from the conversation catalog");
}

QWidget* verifyTeamRole(InstalledHost& host, const QJsonObject& expected, const QJsonObject& role)
{
    const auto title = roleTitle(role);
    QWidget* page = nullptr;
    until([&] {
        page = host.chat()->findChild<QWidget*>("loomAiTeamResult");
        if (!page || !page->isVisible()) return false;
        const auto* heading = page->findChild<QLabel*>("loomAiDelegatedReviewTitle");
        return heading && heading->text().contains(title);
    }, "the role did not open in the parent conversation pane");
    verify(!page->isWindow() && !control<QPlainTextEdit>(host, "loomAiPrompt")->isVisible(),
           "the result was not a same-page read-only child view");
    const auto* prompt = page->findChild<QPlainTextEdit*>("loomAiTeamResultPrompt");
    verify(prompt && prompt->isReadOnly() && prompt->toPlainText() == expected.value("prompt").toString(),
           "the saved role result showed a different parent prompt");
    const auto* statusLabel = page->findChild<QLabel*>("loomAiTeamResultStatus");
    const auto status = role.value("status").toString();
    const auto expectedStatus = status == "completed" ? QStringLiteral("已完成") :
        status == "failed" ? QStringLiteral("失败") : QStringLiteral("已取消");
    verify(statusLabel && statusLabel->text().contains(expectedStatus), "the role did not show its recorded terminal state");
    const auto* report = page->findChild<QTextBrowser*>("loomAiTeamResultReport");
    const auto text = role.value("text").toString();
    if (status == "completed") {
        verify(!text.isEmpty() && report && report->isReadOnly() && report->toPlainText() == text,
               "the saved role text was changed, combined, or misattributed");
    } else {
        verify(text.isEmpty() && (!report || report->toPlainText().isEmpty()), "an unsuccessful role exposed report text");
        if (status == "failed") {
            const auto* error = page->findChild<QLabel*>("loomAiTeamResultError");
            verify(error && error->text().contains(QStringLiteral("模型调用失败")) && !error->text().contains("Synthetic private"),
                   "the role did not expose its public failure disposition");
        }
    }
    return page;
}

void verifySavedTeamResults(InstalledHost& host, const QDir& trial, const QDir& evidence, const QString& phase)
{
    QFile expectedFile(trial.filePath("team-results-expected.json"));
    verify(expectedFile.open(QIODevice::ReadOnly), "the original saved team projection fixture is absent");
    const auto results = QJsonDocument::fromJson(expectedFile.readAll()).array();
    verify(results.size() == 3, "the original completed, failed and stopped Runs were not captured");
    auto* composer = control<QPlainTextEdit>(host, "loomAiPrompt");
    for (const auto& run : results) {
        const auto expected = run.toObject();
        const auto session = expected.value("conversation").toString();
        const auto runId = expected.value("run").toString();
        const auto roles = expected.value("roles").toArray();
        verify(roles.size() == 2 && !session.isEmpty() && !runId.isEmpty(), "invalid saved team expectation");
        const auto review = roles.at(0).toObject();
        const auto summary = roles.at(1).toObject();

        selectSession(host, session);
        // Wait for the identity-bearing transcript rather than accepting a stale
        // catalog or answer while a different conversation is still loading.
        until([&] { return composer->isVisible() && reportForAnswer(host, markerFor(session)); },
              "the new parent transcript was not loaded after selecting its conversation");
        control<QPushButton>(host, "loomAiFindToggle")->setChecked(true);
        auto* outline = control<QComboBox>(host, "loomAiOutline");
        if (session == "team-completed") {
            const int competingAnchor = outline->findData("question-" + runId);
            verify(competingAnchor >= 0 && QMetaObject::invokeMethod(outline, "activated", Q_ARG(int, competingAnchor)) &&
                   outline->currentData().toString() != runId, "the competing original question could not be selected");
            auto* scroll = control<QScrollArea>(host, "loomAiTranscriptScroll");
            QPushButton* action = nullptr;
            for (auto* button : scroll->findChildren<QPushButton*>("loomAiOpenTeamResult")) {
                if (button->text().contains(roleTitle(review))) action = button;
            }
            verify(action && action->isVisible() && action->isEnabled(), "the original parent answer had no review navigation");
            action->click();
        } else {
            openRoleFromCatalog(host, "loomAiDelegatedReviews", roleTitle(review));
        }
        verifyTeamRole(host, expected, review);
        openRoleFromCatalog(host, "loomAiChildSessionCatalogButton", roleTitle(summary));
        const QPointer<QWidget> child = verifyTeamRole(host, expected, summary);
        verify(child->grab().save(evidence.filePath(phase + "-" + session + ".png")), "could not capture the saved role view");
        auto* back = child->findChild<QPushButton*>("loomAiReturnFromDelegatedReview");
        verify(back, "the role page did not offer a return to the original Run");
        back->click();
        until([&] { return (!child || !child->isVisible()) && composer->isVisible() && outline->currentData().toString() == runId; },
              "return did not navigate to the exact original parent answer");
    }

    openRoleFromCatalog(host, "loomAiDelegatedReviews", QStringLiteral("结构化摘要"));
    const QPointer<QWidget> old = verifyTeamRole(host, results.at(2).toObject(), results.at(2).toObject().value("roles").toArray().at(1).toObject());
    selectSession(host, "team-direct");
    until([&] {
        return (!old || !old->isVisible()) && composer->isVisible() && !control<QPushButton>(host, "loomAiDelegatedReviews")->isVisible();
    }, "switching to a different conversation left the original role page or catalog visible");
}

void startCompletedTeam(InstalledHost& host, const QDir& trial, const QDir& evidence)
{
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
}

QWidget* waitTeamProgress(InstalledHost& host, const QString& role, const QString& status, const QString& member,
                          const QString& original)
{
    QWidget* page = nullptr;
    until([&] {
        page = host.chat()->findChild<QWidget*>("loomAiTeamResult");
        if (!page || !page->isVisible()) return false;
        const auto* heading = page->findChild<QLabel*>("loomAiDelegatedReviewTitle");
        const auto* progress = page->findChild<QLabel*>("loomAiTeamResultStatus");
        const auto* assigned = page->findChild<QLabel*>("loomAiTeamResultMember");
        return heading && heading->text().contains(role) && progress && progress->isVisible() && progress->text().contains(status) &&
               (member.isEmpty() ? (!assigned || !assigned->isVisible()) :
                (assigned && assigned->isVisible() && assigned->text().contains(member)));
    }, "the installed team child did not show its expected member and progress", 11000);
    const auto* prompt = page->findChild<QPlainTextEdit*>("loomAiTeamResultPrompt");
    verify(!page->isWindow() && prompt && prompt->isReadOnly() && prompt->toPlainText() == original,
           "the role status appeared outside the original same-page child view");
    return page;
}

void writeProgressProof(const QDir& trial, const QString& name, const QByteArray& bytes)
{
    QSaveFile file(trial.filePath(name));
    verify(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(),
           "could not commit a progress test checkpoint");
}

void returnToTeamEntry(InstalledHost& host, const QString& entry)
{
    auto* outline = control<QComboBox>(host, "loomAiOutline");
    control<QPushButton>(host, "loomAiReturnFromDelegatedReview")->click();
    until([&] { return control<QPlainTextEdit>(host, "loomAiPrompt")->isVisible() && outline->currentData().toString() == entry; },
          "the child breadcrumb did not locate the exact original transcript entry");
}

void verifyLiveTeamProgress(InstalledHost& host, const QDir& trial, const QDir& evidence)
{
    until([&] {
        return QFileInfo::exists(trial.filePath("team-text-progress-held")) &&
               control<QPushButton>(host, "loomAiDelegatedReviews")->isVisible();
    }, "both real role requests did not reach the held progress checkpoint", 18000);
    control<QPushButton>(host, "loomAiFindToggle")->setChecked(true);
    auto* outline = control<QComboBox>(host, "loomAiOutline");
    const int original = outline->findText(QStringLiteral("TEAM-COMPLETE-2601"), Qt::MatchContains);
    const int seed = outline->findText(QStringLiteral("TEAM-PRIVATE-HISTORY-2601"), Qt::MatchContains);
    const QString question = outline->itemData(original).toString();
    verify(original >= 0 && question.startsWith(QStringLiteral("question-")) && seed >= 0 &&
           QMetaObject::invokeMethod(outline, "activated", Q_ARG(int, seed)), "the original or competing question anchor was absent");

    openRoleFromCatalog(host, "loomAiDelegatedReviews", reviewerTitle);
    waitTeamProgress(host, reviewerTitle, QStringLiteral("运行中"), reviewerMember, completeText);
    returnToTeamEntry(host, question);
    openRoleFromCatalog(host, "loomAiDelegatedReviews", summaryTitle);
    const QPointer<QWidget> originalPage = waitTeamProgress(host, summaryTitle, QStringLiteral("运行中"), summaryMember, completeText);
    verify(originalPage->grab().save(evidence.filePath("team-progress-both-running.png")), "could not capture running progress");

    writeProgressProof(trial, QStringLiteral("team-text-progress-release-summarizer"), "continue\n");
    auto* completed = waitTeamProgress(host, summaryTitle, QStringLiteral("已完成"), summaryMember, completeText);
    verify(completed == originalPage, "a board refresh replaced the open child page");
    verify(completed->grab().save(evidence.filePath("team-progress-summary-completed.png")), "could not capture mixed progress");
    openRoleFromCatalog(host, "loomAiChildSessionCatalogButton", reviewerTitle);
    const QPointer<QWidget> held = waitTeamProgress(host, reviewerTitle, QStringLiteral("运行中"), reviewerMember, completeText);

    selectSession(host, "team-direct");
    const auto unrelated = [&] {
        return (!held || !held->isVisible()) && control<QPlainTextEdit>(host, "loomAiPrompt")->isVisible() &&
               !control<QPushButton>(host, "loomAiDelegatedReviews")->isVisible();
    };
    until(unrelated, "switching conversations retained the original active role navigation");
    writeProgressProof(trial, QStringLiteral("team-text-progress-release-reviewer"), "continue\n");
    // Wait for the worker to settle while another conversation owns the view.
    until([&] { return QFileInfo::exists(trial.filePath("team-text-progress-reviewer-returned")); },
          "reviewer transport did not finish while the unrelated conversation was selected");
    verify(unrelated(), "a late role update leaked into the unrelated conversation");

    selectSession(host, "team-completed");
    until([&] { return reportForAnswer(host, markerFor("team-completed")); }, "the original team report never settled");
    control<QPushButton>(host, "loomAiFindToggle")->setChecked(true);
    const auto run = question.mid(QStringLiteral("question-").size());
    const int questionIndex = outline->findData(question);
    verify(questionIndex >= 0 && QMetaObject::invokeMethod(outline, "activated", Q_ARG(int, questionIndex)),
           "the original question was missing after the Run completed");
    openRoleFromCatalog(host, "loomAiDelegatedReviews", reviewerTitle);
    waitTeamProgress(host, reviewerTitle, QStringLiteral("已完成"), reviewerMember, completeText);
    returnToTeamEntry(host, run);
    writeProgressProof(trial, QStringLiteral("team-text-progress-original-run"), run.toLatin1());
}

void verifyTeamProgressRetirement(InstalledHost& host, const QDir& trial, const QDir& evidence)
{
    selectSession(host, "team-partial");
    activateTeam(host);
    submit(host, partialText, true);
    until([&] { return QFileInfo::exists(trial.filePath("team-text-partial-held")) &&
                       control<QPushButton>(host, "loomAiDelegatedReviews")->isVisible(); },
          "partial retirement did not reach the held reviewer");
    openRoleFromCatalog(host, "loomAiDelegatedReviews", reviewerTitle);
    waitTeamProgress(host, reviewerTitle, QStringLiteral("运行中"), reviewerMember, partialText);
    host.setEnabled(QStringLiteral("org.loom.ai.agent"), false);
    waitTeamProgress(host, reviewerTitle, QStringLiteral("已中断"), {}, partialText);
    openRoleFromCatalog(host, "loomAiChildSessionCatalogButton", summaryTitle);
    auto* summary = waitTeamProgress(host, summaryTitle, QStringLiteral("已完成"), {}, partialText);
    const auto* report = summary->findChild<QTextBrowser*>("loomAiTeamResultReport");
    verify(report && report->toPlainText() == QStringLiteral("TEAM-SUMMARY-BEFORE-STOP-2601. Pat will check the labels."),
           "retiring the progress provider discarded or replaced the locally saved summary");
    verify(summary->grab().save(evidence.filePath("team-progress-after-agent-retirement.png")), "could not capture local fallback");
}
}

void exerciseInstalledTeamText(InstalledHost& host, const QString& phase, const QString& root, const QString& screenshots)
{
    const QDir trial(root);
    const QDir evidence(screenshots);
    if (phase == "team-text-results-legacy-agent" || phase == "team-text-results-standalone") {
        auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
        const auto teamAvailable = [presets] {
            const auto index = presets->findData(presetId);
            return index >= 0 && presets->itemData(index, Qt::UserRole + 1).toBool();
        };
        if (phase == "team-text-results-legacy-agent") {
            until(teamAvailable, "the older installed Agent was not available");
        } else {
            verify(!teamAvailable() && !control<QComboBox>(host, "loomAiMode")->isEnabled(),
                   "the removed Agent still advertised an executable team option");
        }
        verifySavedTeamResults(host, trial, evidence, phase);
    } else if (phase == "team-text-standalone") {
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
    } else if (phase == "team-text-completed" || phase == "team-text-progress-complete") {
        startCompletedTeam(host, trial, evidence);
        if (phase == "team-text-progress-complete") verifyLiveTeamProgress(host, trial, evidence);
        recordReport(trial, evidence, host, "team-completed");
    } else if (phase == "team-text-progress-retire") {
        verifyTeamProgressRetirement(host, trial, evidence);
    } else if (phase == "team-text-progress-reopen") {
        selectSession(host, "team-completed");
        until([&] { return reportForAnswer(host, markerFor("team-completed")); }, "cold start lost the original team report");
        openRoleFromCatalog(host, "loomAiDelegatedReviews", reviewerTitle);
        auto* reopened = waitTeamProgress(host, reviewerTitle, QStringLiteral("已完成"), reviewerMember, completeText);
        verify(reopened->grab().save(evidence.filePath("team-progress-cold-receipt.png")), "could not capture cold receipt");
        host.setEnabled(QStringLiteral("org.loom.ai.agent"), false);
        auto* local = waitTeamProgress(host, reviewerTitle, QStringLiteral("已完成"), {}, completeText);
        const auto* body = local->findChild<QTextBrowser*>("loomAiTeamResultReport");
        verify(body && body->toPlainText() == QStringLiteral("TEAM-REVIEW-COMPLETED-2601. Confirm the archive time zone."),
               "the cold receipt displaced the original saved role report");
    } else if (phase == "team-text-failure") {
        selectSession(host, "team-failure");
        activateTeam(host);
        submit(host, failureText, true);
        recordReport(trial, evidence, host, "team-failure");
    } else if (phase == "team-text-cancel" || phase == "team-text-progress-cancel") {
        selectSession(host, "team-cancel");
        activateTeam(host);
        submit(host, cancelText, true);
        auto* stop = control<QPushButton>(host, "loomAiStop");
        until([&] { return stop->isVisible() && QFileInfo::exists(trial.filePath("team-text-cancel-held")); },
              "team cancellation never reached two concurrently held model requests", 20000);
        const bool verifyProgress = phase == "team-text-progress-cancel";
        if (verifyProgress) {
            until([&] { return control<QPushButton>(host, "loomAiDelegatedReviews")->isVisible(); },
                  "the cancellable team did not expose its live child navigation");
            openRoleFromCatalog(host, "loomAiDelegatedReviews", reviewerTitle);
            waitTeamProgress(host, reviewerTitle, QStringLiteral("运行中"), reviewerMember, cancelText);
            control<QPushButton>(host, "loomAiReturnFromDelegatedReview")->click();
            until([&] { return stop->isVisible() && stop->isEnabled(); }, "return did not reveal the running parent stop action");
        }
        stop->click();
        checkCancelled(host);
        host.capture(evidence.filePath("team-cancelled.png"));
        if (verifyProgress) {
            until([&] { return control<QPushButton>(host, "loomAiDelegatedReviews")->isVisible(); },
                  "the cancelled team lost its local child navigation");
            openRoleFromCatalog(host, "loomAiDelegatedReviews", reviewerTitle);
            auto* cancelled = waitTeamProgress(host, reviewerTitle, QStringLiteral("已取消"), reviewerMember, cancelText);
            verify(!cancelled->findChild<QTextBrowser*>("loomAiTeamResultReport"), "a cancelled live role exposed a report");
        }
    } else if (phase == "team-text-partial") {
        selectSession(host, "team-partial");
        activateTeam(host);
        submit(host, partialText, true);
        auto* stop = control<QPushButton>(host, "loomAiStop");
        until([&] { return stop->isVisible() && QFileInfo::exists(trial.filePath("team-text-partial-held")); },
              "the partial team case did not persist the earlier role with its sibling still held", 25000);
        stop->click();
        recordReport(trial, evidence, host, "team-partial");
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
