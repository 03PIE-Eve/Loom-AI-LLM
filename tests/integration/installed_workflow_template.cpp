#include "installed_workflow_template.hpp"
#include "installed_chat.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QTextBrowser>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <algorithm>
#include <iostream>

namespace {
const auto originalSession = QStringLiteral("workflow-resume");
const auto cancelSession = QStringLiteral("workflow-cancel");
const auto directSession = QStringLiteral("workflow-direct");
const auto reportHeading = QStringLiteral("需求与方案对照审阅");
const auto reportEvidence = QStringLiteral("The report exports Markdown.");
const auto running = QStringLiteral("运行中");
const auto interrupted = QStringLiteral("已中断");
const auto completed = QStringLiteral("已完成");
const auto cancelled = QStringLiteral("已取消");
const auto pending = QStringLiteral("等待开始");

void selectSession(const InstalledHost& host, const QString& id)
{
    auto* workspace = control<QComboBox>(host, "loomAiWorkspace");
    until([&] { return workspace->count() >= 2; }, "workspaces were not loaded");
    if (workspace->currentIndex() != 0) {
        workspace->setCurrentIndex(0);
        verify(QMetaObject::invokeMethod(workspace, "activated", Qt::DirectConnection, Q_ARG(int, 0)),
               "could not select all workspaces");
    }
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    QTreeWidgetItem* selected = nullptr;
    until([&] {
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            if ((*it)->data(0, Qt::UserRole).toString() != id) continue;
            selected = *it;
            return true;
        }
        return false;
    }, "workflow fixture conversation was not loaded");
    tree->setCurrentItem(selected);
    until([&] { return tree->currentItem() && tree->currentItem()->data(0, Qt::UserRole).toString() == id; },
          "workflow fixture conversation was not selected");
}

template<class T>
T* visibleControl(const InstalledHost& host, const char* objectName)
{
    for (auto* widget : host.chat()->findChildren<T*>(QString::fromLatin1(objectName)))
        if (widget->isVisible()) return widget;
    return nullptr;
}

QWidget* row(const InstalledHost& host, const char* objectName, const QString& id = {})
{
    for (auto* widget : host.chat()->findChildren<QWidget*>(QString::fromLatin1(objectName)))
        if (id.isEmpty() ? widget->isVisible() : widget->property("workflowNodeId").toString() == id)
            return widget;
    return nullptr;
}

QString state(const QWidget* node)
{
    auto* label = node ? node->findChild<QLabel*>("loomAiWorkflowStatus", Qt::FindDirectChildrenOnly) : nullptr;
    return label ? label->accessibleName() : QString{};
}

QString awaitRun(const InstalledHost& host, const QString& expectedRun, const QString& expectedReview)
{
    QString run;
    until([&] {
        const auto* root = row(host, "loomAiWorkflowRun");
        if (!root || state(root) != expectedRun) return false;
        if (state(row(host, "loomAiWorkflowStage", QStringLiteral("extract-requirements"))) != completed ||
            state(row(host, "loomAiWorkflowStage", QStringLiteral("review-coverage"))) != expectedReview ||
            state(row(host, "loomAiWorkflowMember", QStringLiteral("coverage-reviewer"))) != expectedReview ||
            state(row(host, "loomAiWorkflowStage", QStringLiteral("publish-report"))) != (expectedRun == completed ? completed : pending))
            return false;
        run = root->property("workflowNodeId").toString();
        return !run.isEmpty();
    }, "workflow stages or member states did not match the persisted run", 30000);
    return run;
}

QDialog* openWorkflowForm(InstalledHost& host, const QString& session, const QString& requirements, const QString& proposal)
{
    selectSession(host, session);
    auto* launch = control<QPushButton>(host, "loomAiWorkflowTemplates");
    until([&] { return launch->isVisible() && launch->isEnabled(); }, "installed Agent did not expose a workflow launcher");
    launch->click();
    QDialog* dialog = nullptr;
    until([&] { return (dialog = visibleControl<QDialog>(host, "loomAiWorkflowForm")) != nullptr; },
          "the real workflow form did not open");
    auto* req = dialog->findChild<QPlainTextEdit*>("loomAiWorkflowInput_requirements");
    auto* plan = dialog->findChild<QPlainTextEdit*>("loomAiWorkflowInput_proposal");
    auto* submit = dialog->findChild<QPushButton*>("loomAiWorkflowStart");
    verify(req && plan && submit, "the fixed workflow did not expose both approved text fields");
    verify(!submit->isEnabled(), "workflow form was ready before both text fields were entered");
    req->setPlainText(requirements);
    verify(!submit->isEnabled(), "workflow form accepted requirements without a plan");
    plan->setPlainText(proposal);
    until([&] { return submit->isEnabled(); }, "the workflow form rejected both sources");
    return dialog;
}

void startWorkflow(InstalledHost& host, const QString& session, const QString& requirements, const QString& proposal)
{
    openWorkflowForm(host, session, requirements, proposal)->findChild<QPushButton*>("loomAiWorkflowStart")->click();
}

void capture(const InstalledHost& host, const QDir& evidence, const char* fileName)
{
    if (evidence.isAbsolute() && evidence.exists()) host.capture(evidence.filePath(QString::fromLatin1(fileName)));
}

void checkReport(InstalledHost& host, const QDir& evidence, const char* fileName)
{
    const bool live = qEnvironmentVariable("LOOM_AI_WORKFLOW_TEMPLATE_LIVE") == "1";
    const auto locator = live ? reportHeading : reportEvidence;
    const auto previewEvidence = live ? QStringLiteral("R1") : reportEvidence;
    QPushButton* report = nullptr;
    until([&] {
        report = reportForAnswer(host, locator);
        return answersWith(host, locator) == 1 && report && report->isVisible() && report->isEnabled();
    }, "the completed workflow did not have exactly one visible report preview");
    report->click();
    QDialog* dialog = nullptr;
    until([&] { return (dialog = visibleControl<QDialog>(host, "loomAiReportPreview")) != nullptr; },
          "the workflow report preview did not open");
    const auto previews = dialog->findChildren<QTextBrowser*>();
    verify(std::any_of(previews.cbegin(), previews.cend(), [&](const auto* browser) {
        const auto text = browser->toPlainText();
        return text.contains(reportHeading) && text.contains(previewEvidence);
    }),
           "the preview did not show the canonical heading and the saved report evidence");
    if (evidence.isAbsolute() && evidence.exists())
        verify(dialog->grab().save(evidence.filePath(QString::fromLatin1(fileName))), "failed to capture the completed workflow report");
    dialog->reject();
}

QDir workflowTrialDirectory()
{
    const QDir trial(qEnvironmentVariable("LOOM_AI_WORKFLOW_TEMPLATE_TRIAL"));
    verify(trial.isAbsolute() && trial.exists(), "workflow fixture has no trial directory");
    return trial;
}

void waitForCrashHarness()
{
    const auto trial = workflowTrialDirectory();
    QSaveFile marker(trial.filePath(QStringLiteral("workflow-template-ui-ready")));
    verify(marker.open(QIODevice::WriteOnly) && marker.write("ready\n") == 6 && marker.commit(),
           "could not record the observed workflow progress for the crash fixture");
    std::cout << "workflow-template-held-review" << std::endl;
    QEventLoop hold;
    QTimer::singleShot(20000, &hold, &QEventLoop::quit);
    hold.exec();
    verify(false, "the crash harness did not stop the process while reviewing");
}

QDialog* awaitDialog(const InstalledHost& host, const char* objectName)
{
    QDialog* value = nullptr;
    until([&] { return (value = visibleControl<QDialog>(host, objectName)) != nullptr; }, objectName);
    return value;
}

void checkDraft(const InstalledHost& host, const QString& requirements, const QString& proposal)
{
    if (!visibleControl<QDialog>(host, "loomAiWorkflowForm")) {
        auto* launch = control<QPushButton>(host, "loomAiWorkflowTemplates");
        until([&] { return launch->isVisible() && launch->isEnabled(); }, "the workflow draft could not be reopened");
        launch->click();
    }
    auto* form = awaitDialog(host, "loomAiWorkflowForm");
    verify(form->findChild<QPlainTextEdit*>("loomAiWorkflowInput_requirements")->toPlainText() == requirements &&
           form->findChild<QPlainTextEdit*>("loomAiWorkflowInput_proposal")->toPlainText() == proposal,
           "the workbench lost the original workflow text when reviewing a schedule");
}

QDialog* reviewSchedule(const InstalledHost& host, qint64 due, qint64 expires, const QString& requirements,
                        const QString& proposal, const QString& conversation, const QString& workspace)
{
    auto* appointment = control<QPushButton>(host, "loomAiWorkflowScheduleOpen");
    until([&] { return appointment->isVisible() && appointment->isEnabled(); }, "the workflow form did not offer appointment");
    appointment->click();
    auto* editor = awaitDialog(host, "loomAiWorkflowScheduleEditor");
    auto* kind = editor->findChild<QComboBox*>("loomAiWorkflowScheduleKind");
    verify(kind && kind->currentData() == "fixed", "the schedule editor did not choose a one-shot date");
    control<QDateTimeEdit>(host, "loomAiWorkflowScheduleDue")->setDateTime(QDateTime::fromMSecsSinceEpoch(due));
    control<QDateTimeEdit>(host, "loomAiWorkflowScheduleExpires")->setDateTime(QDateTime::fromMSecsSinceEpoch(expires));
    auto* review = control<QPushButton>(host, "loomAiWorkflowScheduleReviewButton");
    until([&] { return review->isVisible() && review->isEnabled(); }, "schedule review was not available");
    review->click();
    auto* approval = awaitDialog(host, "loomAiWorkflowScheduleReviewDialog");
    const auto text = [&](const char* name) { return control<QLabel>(host, name)->text(); };
    const auto utc = [](qint64 stamp) { return QDateTime::fromMSecsSinceEpoch(stamp, Qt::UTC).toString(Qt::ISODateWithMs); };
    verify(text("loomAiWorkflowScheduleReviewTemplate").contains(QStringLiteral("requirements-coverage/v1")) &&
           text("loomAiWorkflowScheduleReviewConversation") == conversation &&
           text("loomAiWorkflowScheduleReviewWorkspace") == workspace &&
           text("loomAiWorkflowScheduleReviewModel") == qEnvironmentVariable("LOOM_AI_VLLM_MODEL") &&
           text("loomAiWorkflowScheduleReviewEndpoint") == qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT") &&
           text("loomAiWorkflowScheduleReviewRule") == QStringLiteral("一次") &&
           text("loomAiWorkflowScheduleReviewDue").contains(utc(due)) &&
           text("loomAiWorkflowScheduleReviewExpires").contains(utc(expires)) &&
           text("loomAiWorkflowScheduleReviewMaxRuns") == "1", "schedule approval did not display the frozen identity and time");
    auto* acceptedRequirements = control<QPlainTextEdit>(host, "loomAiWorkflowScheduleReviewInput_requirements");
    auto* acceptedProposal = control<QPlainTextEdit>(host, "loomAiWorkflowScheduleReviewInput_proposal");
    verify(acceptedRequirements->isReadOnly() && acceptedProposal->isReadOnly() &&
           acceptedRequirements->toPlainText() == requirements && acceptedProposal->toPlainText() == proposal,
           "schedule approval did not display both exact readonly sources");
    return approval;
}

QDialog* showScheduleList(const InstalledHost& host)
{
    auto* dialog = visibleControl<QDialog>(host, "loomAiWorkflowSchedulesDialog");
    if (dialog) return dialog;
    auto* launch = control<QPushButton>(host, "loomAiWorkflowSchedules");
    until([&] { return launch->isVisible() && launch->isEnabled(); }, "the current workflow appointments list did not open");
    launch->click();
    return awaitDialog(host, "loomAiWorkflowSchedulesDialog");
}

QString awaitAppointment(const InstalledHost& host, const QString& status, bool canRevoke)
{
    auto* rows = control<QListWidget>(host, "loomAiWorkflowScheduleRows");
    auto* revoke = control<QPushButton>(host, "loomAiWorkflowScheduleRevoke");
    until([&] {
        return rows->count() == 1 && rows->item(0)->text().contains(status) && revoke->isEnabled() == canRevoke &&
            !rows->item(0)->data(Qt::UserRole).toString().isEmpty();
    }, "the appointment did not show the expected durable status");
    return rows->item(0)->data(Qt::UserRole).toString();
}

void createScheduledTemplates(InstalledHost& host, const QDir& evidence)
{
    bool valid = false;
    const auto due = qEnvironmentVariable("LOOM_AI_WORKFLOW_TEMPLATE_SCHEDULE_DUE_MS").toLongLong(&valid);
    verify(valid && due > QDateTime::currentMSecsSinceEpoch() && due % 1000 == 0,
           "the schedule fixture did not receive a future whole-second due date");
    const auto expires = due + 300000;
    const auto requirements = QStringLiteral("The report must export Markdown.\nPrinting must retain the legend.");
    const auto proposal = QStringLiteral("The report exports Markdown.\nLegend behavior is pending.");
    openWorkflowForm(host, originalSession, requirements, proposal);
    auto* review = reviewSchedule(host, due, expires, requirements, proposal, QStringLiteral("Workflow Resume"), QStringLiteral("Workflow Alpha"));
    const QPointer<QPushButton> declined = review->findChild<QPushButton*>("loomAiWorkflowScheduleConfirm");
    review->reject();
    if (declined) QMetaObject::invokeMethod(declined.data(), "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    awaitDialog(host, "loomAiWorkflowScheduleEditor")->reject();
    checkDraft(host, requirements, proposal);
    auto* list = showScheduleList(host);
    verify(control<QListWidget>(host, "loomAiWorkflowScheduleRows")->count() == 0, "declining confirmation created an appointment");
    list->reject();

    review = reviewSchedule(host, due, expires, requirements, proposal, QStringLiteral("Workflow Resume"), QStringLiteral("Workflow Alpha"));
    const QPointer<QPushButton> obsolete = review->findChild<QPushButton*>("loomAiWorkflowScheduleConfirm");
    selectSession(host, cancelSession);
    until([&] { return !visibleControl<QDialog>(host, "loomAiWorkflowScheduleReviewDialog"); },
          "switching workspace and session left an active workflow approval");
    selectSession(host, originalSession);
    if (obsolete) QMetaObject::invokeMethod(obsolete.data(), "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    checkDraft(host, requirements, proposal);

    review = reviewSchedule(host, due, expires, requirements, proposal, QStringLiteral("Workflow Resume"), QStringLiteral("Workflow Alpha"));
    if (evidence.isAbsolute() && evidence.exists())
        verify(review->grab().save(evidence.filePath(QStringLiteral("workflow-template-schedule-approval.png"))),
               "failed to capture the appointment consent");
    control<QPushButton>(host, "loomAiWorkflowScheduleConfirm")->click();
    list = showScheduleList(host);
    awaitAppointment(host, QStringLiteral("等待到期"), true);
    list->reject();
    checkDraft(host, requirements, proposal);

    const auto otherRequirements = QStringLiteral("The alternate report must export CSV.");
    const auto otherProposal = QStringLiteral("The alternate report exports CSV.");
    openWorkflowForm(host, cancelSession, otherRequirements, otherProposal);
    reviewSchedule(host, due, expires, otherRequirements, otherProposal, QStringLiteral("Workflow Cancel"), QStringLiteral("Workflow Beta"));
    control<QPushButton>(host, "loomAiWorkflowScheduleConfirm")->click();
    showScheduleList(host);
    const auto before = awaitAppointment(host, QStringLiteral("等待到期"), true);
    control<QPushButton>(host, "loomAiWorkflowScheduleRevoke")->click();
    verify(awaitAppointment(host, QStringLiteral("已撤销"), false) == before, "revocation replaced the original appointment");
    verify(QDateTime::currentMSecsSinceEpoch() < due, "the host did not revoke the second appointment before its occurrence");
}
} // namespace

void exerciseInstalledWorkflowTemplate(InstalledHost& host, const QString& phase, const QString& evidence)
{
    const QDir captures(evidence);
    if (phase == "workflow-template-start") {
        startWorkflow(host, originalSession, QStringLiteral("The report must export Markdown.\nPrinting must retain the legend."),
                      QStringLiteral("The report exports Markdown.\nLegend behavior is pending."));
        awaitRun(host, running, running);
        capture(host, captures, "workflow-template-running.png");
        waitForCrashHarness();
    } else if (phase == "workflow-template-resume") {
        selectSession(host, originalSession);
        const auto originalRun = awaitRun(host, interrupted, interrupted);
        verify(answersWith(host, reportEvidence) == 0, "an interrupted workflow already published a report");
        capture(host, captures, "workflow-template-interrupted.png");
        QPushButton* resume = nullptr;
        until([&] {
            resume = visibleControl<QPushButton>(host, "loomAiWorkflowResume");
            return resume && resume->isEnabled();
        }, "the cold workflow could not be resumed");
        resume->click();
        verify(awaitRun(host, completed, completed) == originalRun, "resume created a different workflow Run");
        checkReport(host, captures, "workflow-template-resumed-report.png");
    } else if (phase == "workflow-template-reopen") {
        selectSession(host, originalSession);
        awaitRun(host, completed, completed);
        verify(!visibleControl<QPushButton>(host, "loomAiWorkflowResume") &&
               !visibleControl<QPushButton>(host, "loomAiWorkflowCancel"),
               "a terminal workflow still accepted actions");
        checkReport(host, captures, "workflow-template-reopened-report.png");
    } else if (phase == "workflow-template-cancel") {
        startWorkflow(host, cancelSession, QStringLiteral("The alternate report must export CSV."),
                      QStringLiteral("The alternate report exports CSV."));
        const auto originalRun = awaitRun(host, running, running);
        const auto trial = workflowTrialDirectory();
        until([&] { return trial.exists(QStringLiteral("held-template-cancel")); },
              "the model server did not observe the live review before cancellation");
        QPushButton* stop = nullptr;
        until([&] {
            stop = visibleControl<QPushButton>(host, "loomAiWorkflowCancel");
            return stop && stop->isEnabled();
        }, "the active workflow could not be cancelled");
        stop->click();
        verify(awaitRun(host, cancelled, cancelled) == originalRun, "cancellation changed the workflow Run");
        verify(!visibleControl<QPushButton>(host, "loomAiWorkflowResume") &&
               answersWith(host, QStringLiteral("The alternate report exports CSV.")) == 0,
               "a cancelled workflow exposed a report or resume action");
        capture(host, captures, "workflow-template-cancelled.png");
    } else {
        verify(phase == "workflow-template-standalone", "unexpected installed workflow phase");
        selectSession(host, directSession);
        verify(!visibleControl<QPushButton>(host, "loomAiWorkflowTemplates"), "LLM alone advertised a workflow provider");
        submit(host, QStringLiteral("Answer the WORKFLOW-DIRECT fixture."));
        until([&] { return answersWith(host, QStringLiteral("Workflow standalone fixture response.")) == 1; },
              "LLM alone did not answer the direct question");
    }
}

void exerciseInstalledWorkflowSchedule(InstalledHost& host, const QString& phase, const QString& evidence)
{
    const QDir captures(evidence);
    const QDir trial(qEnvironmentVariable("LOOM_AI_WORKFLOW_TEMPLATE_TRIAL"));
    verify(!host.chat(), "scheduled workflow opened the AI view before the fixture requested it");
    if (phase == "workflow-template-schedule-create") {
        host.showChat();
        createScheduledTemplates(host, captures);
        return;
    }
    const bool due = phase == "workflow-template-schedule-deliver";
    verify(due || phase == "workflow-template-schedule-reopen", "unexpected scheduled template fixture phase");
    if (due) {
        until([&] { return QFileInfo::exists(trial.filePath(QStringLiteral("scheduled-template-model-replied"))); },
              "the due template did not finish both model calls with its view closed", 80000);
    } else {
        QElapsedTimer quiet;
        quiet.start();
        until([&] { return quiet.elapsed() >= 2100; }, "the terminal scheduled workflow did not stay open through polling");
    }
    verify(!host.chat(), "settling a scheduled workflow requested an AI view");
    host.showChat();
    selectSession(host, originalSession);
    const auto run = awaitRun(host, completed, completed);
    const auto savedRun = trial.filePath(QStringLiteral("scheduled-template-original-run"));
    if (due) {
        QSaveFile persisted(savedRun);
        const auto bytes = run.toUtf8();
        verify(persisted.open(QIODevice::WriteOnly) && persisted.write(bytes) == bytes.size() && persisted.commit(),
               "could not preserve the original scheduled Run identity");
    } else {
        QFile persisted(savedRun);
        verify(persisted.open(QIODevice::ReadOnly) && persisted.readAll() == run.toUtf8(),
               "cold reopen replaced the scheduled workflow Run");
    }
    checkReport(host, captures, due ? "workflow-template-schedule-report.png" : "workflow-template-schedule-reopened.png");
    auto* list = showScheduleList(host);
    awaitAppointment(host, QStringLiteral("已达执行次数上限"), false);
    list->reject();
    selectSession(host, cancelSession);
    until([&] { return !row(host, "loomAiWorkflowRun"); }, "revocation before due left a workflow Run in the second workspace");
}
