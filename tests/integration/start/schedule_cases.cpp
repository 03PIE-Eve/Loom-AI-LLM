#include "schedule_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/schedule_session.hpp>
#include <loom_ai/workflow_session.hpp>
#include <QAbstractButton>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTimeEdit>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTemporaryDir>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class ScheduleCases {
public:
    explicit ScheduleCases(InstalledHost& host)
        : page(host.chat()), sessions(host.service<SessionPort>({sessionKey})),
          schedules(host.service<ScheduleSessionPort>({scheduleSessionKey})),
          workflows(host.service<WorkflowSessionPort>({workflowSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        verify(page && listener && state.agentAvailable && !state.selectedId.isEmpty() && !state.busy &&
               state.turns.size() == 3, "expected an active synthetic conversation");
    }

    void exercise()
    {
        const auto original = state.selectedId;
        command(SessionAction::Select);
        immediate();
        const auto session = state.selectedId;
        verify(read().rows.isEmpty(), "new conversation already has schedules");
        material();
        workflow();
        command(SessionAction::Select);
        command(SessionAction::Select, session);
        // Session publishes the answer before the timer acknowledges the final occurrence.
        until([&] {
            const auto rows = read().rows;
            if (rows.size() != 2 || rows.first().id == rows.last().id) return false;
            for (const auto& row : rows)
                if (row.canCancel || row.rule || row.approvedRuns != 1 || row.admittedRuns != 1) return false;
            return true;
        }, "a one-off workflow was not settled exactly once", 10000);
        verify(state.turns.size() == 3 && state.turns.at(1).answer.contains("73648"),
               "reopened conversation lost a scheduled run");
        checked(workflows.withService([&](WorkflowSessionPort& port) {
            WorkflowSessionSnapshot saved;
            auto watch = port.watch([&](const auto& next) { saved = next; });
            verify(watch && saved.sessionId == session && saved.workflows.size() == 1,
                   "scheduled template report missing after reopen");
            const auto& result = saved.workflows.first();
            verify(result.identity.templateId == templateId && result.identity.owner.runId == state.turns.last().runId &&
                   result.identity.inputSha256 == workflowInputDigest(templateId, inputs) &&
                   result.status == WorkflowStatus::Completed && !result.report.trimmed().isEmpty(),
                   "scheduled template report does not match the approved inputs");
        }));
        command(SessionAction::Archive, session);
        command(SessionAction::Select, original);
        send("/agent");
        verify(state.selectedId == original && state.turns.size() == 3, "workflow tests changed the original session");
        std::cout << "Reopened both one-off workflows and verified the saved template report.\n" << std::flush;
    }

private:
    void command(SessionAction action, const QString& id = {})
    {
        settled(sessions.invoke([request = SessionCommand{action, id, {}}](SessionPort& port) {
            return port.command(request);
        }));
    }

    ScheduleSnapshot read() const
    {
        ScheduleSnapshot result;
        checked(schedules.withService([&](ScheduleSessionPort& port) { result = port.schedules(); }));
        if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
        verify(result.available && result.templateOnce && !result.historyId.isEmpty() && result.sessionId == state.selectedId,
               "wrong schedule scope or incomplete workflow services");
        return result;
    }

    template<class T>
    T* visible(const char* name) const
    {
        for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
            if (item->isVisible()) return item;
        return nullptr;
    }

    template<class T>
    T* control(const char* name) const
    {
        T* found = nullptr;
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            found = visible<T>(name);
            return found && found->isEnabled();
        }, name);
        return found;
    }

    void click(const char* name) const { control<QAbstractButton>(name)->click(); }

    void send(const QString& text) const
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }

    void selectFile(const char* pickerId, const QString& path, const QByteArray& bytes)
    {
        QFile file(path);
        verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size(),
               "cannot create synthetic document");
        file.close();
        auto* picker = control<QFileDialog>(pickerId);
        picker->selectFile(path);
        verify(picker->selectedFiles() == QStringList{path}, "wrong synthetic document selected");
        static_cast<QDialog*>(picker)->accept();
    }

    void completed(int count, const QString& marker = {})
    {
        until([&] {
            if (state.turns.size() < count) return false;
            const auto& turn = state.turns.last();
            verify(state.turns.size() == count && turn.pendingActionId.isEmpty(), "duplicate dispatch or unexpected approval");
            if (state.busy || turn.running) return false;
            if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
            verify(!turn.cancelled && turn.agent && !turn.answer.trimmed().isEmpty(), "workflow failed to finish");
            if (marker.isEmpty()) verify(turn.presetId == "workflow-template", "wrong template run");
            else verify(turn.presetId == "material-workflow" && turn.references.size() == 1 &&
                        turn.answer.contains(marker), "summary did not use the approved document");
            return true;
        }, "workflow did not finish", 90000);
    }

    void immediate()
    {
        QTemporaryDir temp;
        verify(temp.isValid(), "cannot isolate immediate summary");
        send("/material-workflow");
        send("/attach");
        selectFile("LoomAiDocumentPicker", temp.filePath("immediate.txt"), "活动编号为 41857。");
        send(prompt);
        click("LoomAiApprove");
        verify(control<QLabel>("LoomAiToolSummary")->text().contains("immediate.txt") &&
               state.turns.size() == 1 && !state.turns.first().pendingActionId.isEmpty(),
               "no explicit approval for the immediate workflow document");
        click("LoomAiAllowTool");
        completed(1, "41857");
        std::cout << "Completed the immediate summary with explicit read approval.\n" << std::flush;
    }

    void schedule(const QByteArray& digest, const QByteArray& bytes = {})
    {
        const bool material = !bytes.isEmpty();
        const int oldCount = material ? 0 : 1;
        const QPointer<QDialog> dialog = control<QDialog>("LoomAiScheduledWorkflowDialog");
        auto* date = control<QDateTimeEdit>("LoomAiScheduledWorkflowDue");
        date->setDateTime(QDateTime::currentDateTime().addSecs(5));
        const auto due = date->dateTime().toMSecsSinceEpoch();
        control<QDateTimeEdit>("LoomAiScheduledWorkflowExpires")->setDateTime(date->dateTime().addSecs(300));
        click("LoomAiScheduledWorkflowReviewButton");
        const QPointer<QDialog> review = control<QDialog>("LoomAiScheduledWorkflowReviewDialog");
        const auto text = control<QPlainTextEdit>("LoomAiScheduledWorkflowReviewPrompt")->toPlainText();
        verify(control<QLabel>("LoomAiScheduledWorkflowReviewSha256")->text() == QString::fromLatin1(digest) &&
               control<QLabel>("LoomAiScheduledWorkflowReviewModel")->text() == state.turns.first().model &&
               control<QLabel>("LoomAiScheduledWorkflowReviewEndpoint")->text() == "http://127.0.0.1:8000/v1/chat/completions" &&
               read().rows.size() == oldCount, "wrong review scope or schedule created without confirmation");
        if (material) {
            verify(text == prompt && control<QPlainTextEdit>("LoomAiScheduledWorkflowReviewPreview")->toPlainText().toUtf8() == bytes,
                   "document preview changed");
            review->reject();
            until([&] { return !review; }, "declined review remained open");
            verify(read().rows.isEmpty(), "declined schedule was applied");
            click("LoomAiScheduledWorkflowReviewButton");
        } else {
            for (const auto& input : inputs) verify(text.contains(input.text), "template input missing in review");
        }
        verify(control<QDialog>("LoomAiScheduledWorkflowReviewDialog")->grab().save(
                   material ? "start-schedule-document.png" : "start-schedule-template.png"), "cannot capture review");
        click("LoomAiScheduledWorkflowConfirm");
        until([&] {
            if (!dialog || !dialog->isEnabled()) return false;
            if (auto* status = visible<QLabel>("LoomAiScheduledWorkflowStatus"); status && read().rows.size() == oldCount)
                throw std::runtime_error(status->text().toStdString());
            return read().rows.size() == oldCount + 1;
        }, "schedule not saved");
        const auto rows = read().rows;
        auto* list = control<QListWidget>("LoomAiScheduledWorkflowRows");
        verify(list->count() == rows.size() && rows.last().dueAtUtcMs == due && rows.last().canCancel &&
               rows.last().admittedRuns == 0 && rows.last().templateId == (material ? QString{} : templateId) &&
               state.turns.size() == oldCount + 1 && QDateTime::currentMSecsSinceEpoch() < due,
               "workflow started early or was not scheduled correctly");
        dialog->reject();
        until([&] { return !dialog; }, "schedule dialog remained open");
    }

    void material()
    {
        {
            QTemporaryDir temp;
            verify(temp.isValid(), "cannot isolate scheduled summary");
            const QByteArray bytes = "活动编号为 73648。";
            send("/schedule");
            click("LoomAiScheduledWorkflowChoose");
            selectFile("LoomAiScheduledWorkflowPicker", temp.filePath("scheduled.txt"), bytes);
            control<QPlainTextEdit>("LoomAiScheduledWorkflowPrompt")->setPlainText(prompt);
            schedule(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(), bytes);
            verify(temp.remove(), "scheduled document should be removable before execution");
        }
        completed(2, "73648");
        std::cout << "Ran a scheduled summary from the approved snapshot after removing the file.\n" << std::flush;
    }

    void workflow()
    {
        send("/workflow");
        const QPointer<QDialog> editor = control<QDialog>("LoomAiWorkflowEditor");
        auto* templates = control<QComboBox>("LoomAiWorkflowTemplate");
        const auto index = templates->findData(templateId);
        verify(index >= 0, "requirements coverage is unavailable");
        templates->setCurrentIndex(index);
        for (auto* field : editor->findChildren<QPlainTextEdit*>("LoomAiWorkflowInput"))
            for (const auto& input : inputs)
                if (field->isVisible() && field->property("fieldId").toString() == input.id) field->setPlainText(input.text);
        click("LoomAiWorkflowSchedule");
        schedule(workflowInputDigest(templateId, inputs));
        editor->reject();
        until([&] { return !editor; }, "workflow editor remained open");
        completed(3);
    }

    QWidget* page;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<ScheduleSessionPort> schedules;
    plugin_runtime::ServiceRef<WorkflowSessionPort> workflows;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
    const QString prompt = "请用一句话总结资料，务必原样保留五位活动编号。";
    const QString templateId = "requirements-coverage/v1";
    const QVector<WorkflowTextField> inputs{{"requirements", "允许登录。"}, {"proposal", "登录页允许登录。"}};
};
}

void exerciseSchedules(InstalledHost& host)
{
    ScheduleCases(host).exercise();
}
