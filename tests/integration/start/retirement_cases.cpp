#include "retirement_cases.hpp"
#include "../installed_host.hpp"
#include <loom_ai/workflow_session.hpp>
#include <loom_ai/schedule_session.hpp>
#include <QAbstractButton>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStandardPaths>
#include <QTextBrowser>
#include <cstdlib>
#include <iostream>

namespace {
using namespace loom_ai::ports;
const QString templateId = "requirements-coverage/v1";
const QVector<WorkflowTextField> fields{{"requirements", "The report must export Markdown."},
                                        {"proposal", "The report exports Markdown."}};
const QString summary = "TEAM-SUMMARY-SAVED";

class Trial {
public:
    Trial(InstalledHost& host, QDir root, QString model, unsigned short port)
        : host(host), root(std::move(root)), model(std::move(model)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            observer = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        checked(host.service<SessionDetailsPort>({sessionDetailsKey}).withService([this](SessionDetailsPort& service) {
            reports = service.watch([this](const SessionDetailsSnapshot& next) { details = next; });
        }));
        checked(host.service<WorkflowSessionPort>({workflowSessionKey}).withService([this](WorkflowSessionPort& service) {
            workflows = service.watch([this](const WorkflowSessionSnapshot& next) { view = next; });
        }));
    }

    void configure()
    {
        until([&] { return state.agentAvailable && state.questionAvailable; }, "missing agent or questions");
        verify(!state.busy && state.sessions.isEmpty(), "unexpected prior history");
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model dialog did not close");
    }

    void select()
    {
        until([&] { return state.sessions.size() == 1; }, "wrong number of saved sessions");
        const auto id = state.sessions.first().id;
        if (state.selectedId != id)
            settled(sessions.invoke([id](SessionPort& service) { return service.command({SessionAction::Select, id, {}}); }));
        until([&] { return !state.turns.isEmpty(); }, "missing saved turn");
    }

    void question(const QString& stage)
    {
        if (stage == "ask") {
            send("/ask");
            send("Configure the report.");
        }
        if (!stage.endsWith("-cold")) {
            until([&] { return state.turns.size() == 1 && state.turns.first().question.has_value(); }, "missing pending question");
            control<QAbstractButton>("LoomAiCancelQuestion");
            if (stage == "ask") return;
            if (stage == "cancel") click("LoomAiCancelQuestion");
            else if (stage == "answer-last") {
                auto* batches = control<QComboBox>("LoomAiQuestionBatches");
                verify(batches->count() == 2 && state.turns.first().question->sequence == 2, "missing earlier question batch");
                QPointer<QAbstractButton> stale = control<QAbstractButton>("LoomAiSubmitQuestion");
                verifyEarlier(batches);
                if (stale) stale->click();
                verify(!state.turns.first().running, "detached submit button was actionable");
                batches->setCurrentIndex(0);
                control<QPlainTextEdit>("LoomAiQuestionCustomText")->setPlainText("Short.");
                click("LoomAiSubmitQuestion");
            }
            else {
                choose("PDF");
                // Selecting the single-choice option advances to the next page.
                choose("Summary");
                choose("Details");
                control<QPlainTextEdit>("LoomAiQuestionCustomText")->setPlainText("Add appendix.");
                click("LoomAiQuestionNext");
                click("LoomAiQuestionSkip");
                click("LoomAiSubmitQuestion");
                until([&] { return state.turns.first().question && state.turns.first().question->sequence == 2; },
                      "follow-up question not received");
                return;
            }
        }
        until([&] { return finished(1) && !state.turns.first().question && !visible<QAbstractButton>("LoomAiSubmitQuestion"); },
              "pending question did not resolve");
        const auto& turn = state.turns.first();
        verify(stage.startsWith("cancel") ? turn.cancelled && turn.answer.isEmpty() : !turn.cancelled && turn.answer == "Report ready.",
               "unexpected final question state");
        verify(visible<QPlainTextEdit>("LoomAiComposer") && !visible<QAbstractButton>("LoomAiCancelQuestion"),
               "history owns the composer or allows cancellation");
        if (stage == "answer-cold") {
            auto* batches = control<QComboBox>("LoomAiQuestionBatches");
            auto* saved = control<QPlainTextEdit>("LoomAiQuestionCustomText");
            verify(saved->isReadOnly() && saved->toPlainText() == "Short.", "last batch was not preserved");
            verifyEarlier(batches);
            settled(sessions.invoke([](SessionPort& service) { return service.command({SessionAction::Select, {}}); }));
            verify(!visible<QLabel>("LoomAiQuestionPrompt"), "another session shows stale questions");
        }
    }

    void verifyEarlier(QComboBox* batches)
    {
        batches->setCurrentIndex(1);
        verify(control<QLabel>("LoomAiQuestionPrompt")->text() == "Which format?" &&
               !visible<QAbstractButton>("LoomAiSubmitQuestion") && !visible<QAbstractButton>("LoomAiCancelQuestion"),
               "earlier question still accepts a response");
        bool found = false;
        for (const auto* option : host.chat()->findChildren<QAbstractButton*>("LoomAiQuestionOption"))
            if (option->isVisible() && option->text() == "PDF" && !option->isEnabled() && option->isChecked()) found = true;
        verify(found, "missing read-only single choice");
        click("LoomAiQuestionNext");
        auto* text = control<QPlainTextEdit>("LoomAiQuestionCustomText");
        verify(text->isReadOnly() && text->toPlainText() == "Add appendix.", "earlier custom text changed");
    }

    void team(const QString& stage)
    {
        if (!stage.endsWith("-cold")) {
            send("/team-text");
            send("Synthetic team plan.");
            if (stage != "team-fail") {
                until([&] {
                    bool done = false, pending = false;
                    for (const auto& row : details.reports) {
                        if (row.role == "summarizer") done = row.status == "board-completed";
                        if (row.role == "reviewer") pending = row.status == "board-running";
                    }
                    return done && pending && root.exists("review-entered");
                }, "missing partial team progress before provider retirement");
                if (stage == "team-stop") click("LoomAiStop");
                else if (stage == "team-wait") {
                    // 管理器必须等租约归还。明确停止当前回合后，停用操作才可以提交。
                    const auto pending = host.changeEnabled("org.loom.ai.agent", false);
                    verify(!pending.isReady() && state.agentAvailable, "retired provider during an active call");
                    click("LoomAiStop");
                    settled(pending);
                } else host.disableEntry("loom.ai.agent");
                QFile release(root.filePath("release"));
                verify(release.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot release synthetic late reply");
                release.close();
                until([&] { return root.exists("late"); }, "missing late model reply");
            }
        }
        until([&] { return finished(1); }, "team did not finish");
        if (stage.startsWith("team-agent") || stage.startsWith("team-wait"))
            verify(!state.agentAvailable, "retired Agent unexpectedly available");
        const auto& turn = state.turns.first();
        verify(turn.answer.contains(summary) && !turn.answer.contains("POISON"), "team lost a completed sibling or accepted a late reply");
        verify(details.reports.size() == 2, "missing team reports");
        click("LoomAiChildSessions");
        auto* roles = control<QComboBox>("LoomAiChildRoles");
        const auto index = roles->findData("summarizer", Qt::UserRole + 2);
        verify(roles->count() == 2 && index >= 0 && roles->itemData(index).toString() == turn.runId, "incorrect child selection");
        roles->setCurrentIndex(index);
        auto* body = control<QTextBrowser>("LoomAiChildReportText");
        verify(body->isReadOnly() && body->toPlainText().contains(summary), "completed child missing");
        roles->setCurrentIndex(1 - index);
        verify(!body->toPlainText().contains(summary) && !body->toPlainText().contains("POISON"), "failed child exposed sibling or stale reply");
        click("LoomAiChildParent");
    }

    void workflow(const QString& stage)
    {
        if (stage == "schedule" || stage == "schedule-revoke" || stage == "schedule-reroute") {
            send("Private seed");
            until([&] { return finished(1); }, "missing schedule seed");
            verify(state.turns.first().answer == "Seed stored.", "seed failed");
            editTemplate();
            click("LoomAiWorkflowSchedule");
            auto* due = control<QDateTimeEdit>("LoomAiScheduledWorkflowDue");
            due->setDateTime(QDateTime::currentDateTime().addSecs(6));
            control<QDateTimeEdit>("LoomAiScheduledWorkflowExpires")->setDateTime(due->dateTime().addSecs(300));
            for (const bool approve : {false, true}) {
                click("LoomAiScheduledWorkflowReviewButton");
                QPointer<QDialog> review = control<QDialog>("LoomAiScheduledWorkflowReviewDialog");
                const auto text = control<QPlainTextEdit>("LoomAiScheduledWorkflowReviewPrompt")->toPlainText();
                for (const auto& input : fields) verify(text.contains(input.text), "missing approved field");
                verify(!text.contains("Private seed") && control<QLabel>("LoomAiScheduledWorkflowReviewSha256")->text() ==
                       QString::fromLatin1(workflowInputDigest(templateId, fields)) &&
                       control<QLabel>("LoomAiScheduledWorkflowReviewModel")->text() == model &&
                       control<QLabel>("LoomAiScheduledWorkflowReviewEndpoint")->text() == endpoint, "approval scope changed");
                if (approve) click("LoomAiScheduledWorkflowConfirm");
                else review->reject();
                until([&] { return !review; }, "review did not close");
                if (!approve) verify(state.turns.size() == 1 && !state.busy, "rejected schedule started");
            }
            until([&] {
                auto* rows = visible<QListWidget>("LoomAiScheduledWorkflowRows");
                return rows && rows->count() == 1 && rows->item(0)->data(Qt::UserRole + 1).toBool();
            }, "wrong schedule count");
            if (stage == "schedule-revoke") {
                click("LoomAiScheduledWorkflowCancel");
                until([&] {
                    auto* rows = visible<QListWidget>("LoomAiScheduledWorkflowRows");
                    return rows && rows->count() == 1 && !rows->item(0)->data(Qt::UserRole + 1).toBool();
                }, "revocation not committed");
            } else if (stage == "schedule-reroute") {
                control<QDialog>("LoomAiScheduledWorkflowDialog")->reject();
                control<QDialog>("LoomAiWorkflowEditor")->reject();
                openInstalledModelSettings();
                control<QLineEdit>("LoomAiModelId")->setText("synthetic-changed");
                click("LoomAiSaveModel");
                until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model change failed");
            }
            return;
        }
        if (stage == "schedule-revoked-cold" || stage == "schedule-rerouted-cold") {
            const auto schedules = host.service<ScheduleSessionPort>({scheduleSessionKey});
            until([&] {
                ScheduleSnapshot current;
                checked(schedules.withService([&](ScheduleSessionPort& s) { current = s.schedules(); }));
                return current.rows.size() == 1 && !current.rows.first().canCancel && !current.rows.first().admittedRuns;
            }, "revoked or rerouted schedule remained active");
            verify(finished(1) && view.workflows.isEmpty(), "invalid schedule created a run");
            return;
        }
        if (stage == "template-crash") {
            editTemplate();
            click("LoomAiWorkflowStart");
            until([&] { return root.exists("review-entered"); }, "second template request never started");
            verify(state.busy && state.turns.size() == 1, "not interrupted in a live template");
            verifyRetirementTrial(root.absolutePath());
            std::_Exit(87);
        }
        if (stage == "template-resume" || stage == "template-cancel") {
            until([&] { return view.workflows.size() == 1 && view.workflows.first().status == WorkflowStatus::Interrupted; },
                  "template checkpoint not recovered");
            verify(view.workflows.first().stages.first().status == WorkflowStatus::Completed, "lost extraction checkpoint");
            click("LoomAiTurnResource");
            click(stage == "template-resume" ? "LoomAiWorkflowResume" : "LoomAiWorkflowCancel");
        }
        const auto status = stage.contains("cancel") ? WorkflowStatus::Cancelled : WorkflowStatus::Completed;
        until([&] {
            return finished(stage.startsWith("schedule") ? 2 : 1) && view.workflows.size() == 1 && view.workflows.first().status == status;
        }, "wrong terminal template state");
        const auto& workflow = view.workflows.first();
        verify(workflow.identity.inputSha256 == workflowInputDigest(templateId, fields) &&
               workflow.stages.first().status == WorkflowStatus::Completed &&
               (status == WorkflowStatus::Completed ? workflow.report.contains("Markdown") : workflow.report.isEmpty()),
               "wrong template scope, checkpoint or report");
    }

private:
    bool finished(int count) const
    {
        return !state.busy && state.turns.size() == count && !state.turns.last().running;
    }
    void editTemplate()
    {
        send("/workflow");
        auto* dialog = control<QDialog>("LoomAiWorkflowEditor");
        auto* templates = control<QComboBox>("LoomAiWorkflowTemplate");
        const auto index = templates->findData(templateId);
        verify(index >= 0, "requirements template unavailable");
        templates->setCurrentIndex(index);
        for (auto* field : dialog->findChildren<QPlainTextEdit*>("LoomAiWorkflowInput"))
            for (const auto& input : fields)
                if (field->isVisible() && field->property("fieldId").toString() == input.id) field->setPlainText(input.text);
    }
    void choose(const QString& label)
    {
        QAbstractButton* choice = nullptr;
        until([&] {
            for (auto* button : host.chat()->findChildren<QAbstractButton*>("LoomAiQuestionOption"))
                if (button->isVisible() && button->isEnabled() && button->text() == label) choice = button;
            return choice != nullptr;
        }, qPrintable(label));
        choice->click();
    }
    template<class T> T* visible(const char* name) const
    {
        for (auto* child : host.chat()->findChildren<T*>(QString::fromLatin1(name)))
            if (child->isVisible()) return child;
        return nullptr;
    }
    template<class T> T* control(const char* name) const
    {
        T* item = nullptr;
        until([&] { item = visible<T>(name); return item && item->isEnabled(); }, name);
        return item;
    }
    void click(const char* name) const { control<QAbstractButton>(name)->click(); }
    void send(const QString& text)
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }
    InstalledHost& host;
    QDir root;
    QString model, endpoint;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    SessionDetailsSnapshot details;
    WorkflowSessionSnapshot view;
    std::unique_ptr<SessionSubscription> observer, reports, workflows;
};
} // namespace

void verifyRetirementTrial(const QString& workspace)
{
    const auto path = QDir::cleanPath(workspace);
    const auto local = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    verify(QStandardPaths::isTestModeEnabled() && QFileInfo(path).canonicalFilePath() == path &&
           QDir(path).dirName().startsWith("rt-") && QDir::currentPath() == path &&
           QDir::cleanPath(qEnvironmentVariable("USERPROFILE")) == path && local.startsWith(path + "/") &&
           QDir(path).exists("private-retirement-test"), "not an isolated retirement trial");
}

void exerciseRetirement(InstalledHost& host, const QDir& packages, const QDir& root,
                        const QString& model, unsigned short port, const QString& stage)
{
    verifyRetirementTrial(root.absolutePath());
    verify(port && model == "synthetic-retirement", "unexpected retirement fixture");
    const bool fresh = QStringList{"ask", "team-fail", "team-stop", "team-agent", "team-wait", "template-crash", "schedule",
                                   "schedule-revoke", "schedule-reroute"}.contains(stage);
    if (fresh) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(root.filePath("history"));
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", {{"journalDir", root.filePath("journal")}});
        host.configureEntry("loom.ai.agent", {{"workflowDir", root.filePath("workflows")}});
    }
    host.showChat();
    Trial trial(host, root, model, port);
    if (fresh) trial.configure();
    else trial.select();
    if (stage.startsWith("team-")) trial.team(stage);
    else if (stage.startsWith("template-") || stage.startsWith("schedule")) trial.workflow(stage);
    else trial.question(stage);
    std::cout << stage.toStdString() << " passed\n" << std::flush;
}
