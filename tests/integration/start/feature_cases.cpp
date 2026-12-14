#include "feature_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/session.hpp>
#include <loom_ai/skills.hpp>
#include <loom_ai/workflow_session.hpp>
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSet>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTreeWidget>
#include <algorithm>
#include <iostream>

namespace {
using namespace loom_ai::ports;

void writeFixture(const QString& path, const QByteArray& content)
{
    QFile file(path);
    verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(content) == content.size(),
           "cannot create a synthetic test document");
}

bool hasEvent(const SessionTurn& turn, const QString& kind, const QString& id)
{
    return std::any_of(turn.events.cbegin(), turn.events.cend(), [&](const auto& event) {
        return event.kind == kind && event.id == id;
    });
}

// Observe only the public Session projection. All user decisions go through the installed UI.
class Features {
public:
    explicit Features(InstalledHost& app) : host(app), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            subscription = service.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        verify(subscription && state.agentAvailable && !state.selectedId.isEmpty(), "missing active Agent conversation");
    }

    void exercise()
    {
        const auto original = state.selectedId;
        command(SessionAction::Select);
        plan();
        archive();
        send("/agent");
        material(false);
        archive();
        material(true);
        archive();
        search();
        archive();
        question();
        archive();
        skill();
        archive();
        children("delegated-review", "delegated", {"delegated-review"});
        archive();
        children("team-text", "team", {"reviewer", "summarizer"});
        archive();
        workflow();
        archive();
        command(SessionAction::Select, original);
        send("/agent");
        verify(state.selectedId == original && state.turns.size() == 3, "feature runs changed the original conversation");
    }

private:
    void command(SessionAction action, QString id = {}, QString value = {})
    {
        settled(sessions.invoke([request = SessionCommand{action, id, value}](SessionPort& service) {
            return service.command(request);
        }));
    }

    void archive()
    {
        verify(!state.busy && !state.selectedId.isEmpty(), "feature run still active");
        command(SessionAction::Archive, state.selectedId);
        verify(state.selectedId.isEmpty() && state.turns.isEmpty(), "archived feature run still selected");
    }

    template<class T>
    T* visible(const char* name) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
                if (item->isVisible()) return item;
        return nullptr;
    }

    void checkUi() const
    {
        if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
            throw std::runtime_error(error->text().toStdString());
    }

    template<class T>
    T* control(const char* name) const
    {
        T* found = nullptr;
        until([&] {
            checkUi();
            found = visible<T>(name);
            return found && found->isEnabled();
        }, name);
        return found;
    }

    void click(const char* name) const { control<QAbstractButton>(name)->click(); }

    void send(const QString& text) const
    {
        auto* input = control<QPlainTextEdit>("LoomAiComposer");
        verify(!input->isReadOnly(), "feature composer is read-only");
        input->setPlainText(text);
        click("LoomAiSend");
        checkUi();
    }

    SessionTurn awaitTurn(const std::function<bool(const SessionTurn&)>& expected, const char* message) const
    {
        until([&] {
            checkUi();
            if (state.turns.isEmpty()) return false;
            const auto& turn = state.turns.last();
            if (expected(turn)) return true;
            if (!turn.running && !turn.question) {
                if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
                throw std::runtime_error(message);
            }
            return false;
        }, message, 75000);
        return state.turns.last();
    }

    SessionTurn completed() const
    {
        return awaitTurn([](const auto& turn) {
            return turn.agent && !turn.running && !turn.cancelled && !turn.question && turn.error.isEmpty() &&
                   !turn.answer.trimmed().isEmpty() && turn.pendingActionId.isEmpty();
        }, "expected a completed Agent response");
    }

    void plan()
    {
        until([&] {
            return std::any_of(state.presets.cbegin(), state.presets.cend(), [](const auto& entry) {
                return entry.id == "plan";
            });
        }, "the installed Agent did not publish its plan preset");
        send("/plan");
        send("请用两个简短的步骤规划一次纸飞机试飞。");
        const auto turn = completed();
        verify(turn.presetId == "plan" && hasEvent(turn, "plan_step", "plan.step.1"), "no generated plan steps");
        auto* box = control<QCheckBox>("LoomAiPlanStep");
        const auto id = box->property("stepId").toString();
        verify(!box->isChecked() && !id.isEmpty(), "unexpected initial step state");
        box->click();
        const auto marked = [&] {
            if (state.turns.isEmpty()) return false;
            const auto& row = state.turns.last();
            return row.runId == turn.runId && std::any_of(row.events.cbegin(), row.events.cend(), [&](const auto& event) {
                return event.kind == "plan_step" && event.id == id && event.checked;
            });
        };
        until(marked, "plan step was not checked");
        const auto session = state.selectedId;
        command(SessionAction::Select);
        command(SessionAction::Select, session);
        verify(marked() && control<QCheckBox>("LoomAiPlanStep")->isChecked(), "plan check lost on reopening");
        host.capture(QDir::current().filePath("start-plan.png"));
        std::cout << "Generated plan and persisted a checked step.\n" << std::flush;
    }

    QString decide(const QString& scope, bool allow, const QString& capture = {})
    {
        const auto turn = awaitTurn([](const auto& row) { return row.running && !row.pendingActionId.isEmpty(); },
                                    "model finished without requesting the expected tool");
        const auto summary = control<QLabel>("LoomAiToolSummary")->text();
        verify(summary.contains(turn.pendingActionSummary) && turn.pendingActionSummary.contains(scope) &&
               !turn.model.isEmpty() && summary.contains(turn.model) && summary.contains(turn.endpoint) &&
               turn.endpoint == loopbackEndpoint(), "wrong tool scope or destination");
        if (!capture.isEmpty()) host.capture(QDir::current().filePath(capture));
        click(allow ? "LoomAiAllowTool" : "LoomAiDenyTool");
        return "session.decision/" + turn.pendingActionId;
    }

    void material(bool allow)
    {
        QTemporaryDir temp;
        verify(temp.isValid(), "cannot isolate material fixture");
        const auto name = allow ? QStringLiteral("approved.txt") : QStringLiteral("declined.txt");
        const auto path = temp.filePath(name);
        const QByteArray code = allow ? "71642" : "91582";
        writeFixture(path, code);
        send("/attach");
        auto* picker = control<QFileDialog>("LoomAiDocumentPicker");
        picker->selectFile(path);
        static_cast<QDialog*>(picker)->accept();
        verify(control<QAbstractButton>("LoomAiRemoveAttachment")->accessibleName().contains(name),
               "the selected document did not reach the composer");
        send("请务必使用 read_material 工具读取本轮 MaterialId 指定的文档。收到工具结果后只回答文档里的五位数字。");
        click("LoomAiApprove");
        const auto decision = decide(name, allow);
        if (allow) {
            const auto turn = completed();
            verify(hasEvent(turn, "decision_allowed", decision) && turn.answer.contains(QString::fromLatin1(code)),
                   "the approved material did not reach the local model");
        } else {
            const auto turn = awaitTurn([](const auto& row) { return !row.running; }, "denied read did not settle");
            verify(hasEvent(turn, "decision_denied", decision) && !hasEvent(turn, "decision_allowed", decision) &&
                   turn.pendingActionId.isEmpty() && turn.references.isEmpty() && !turn.answer.contains(QString::fromLatin1(code)),
                   "denied material remained available");
        }
        std::cout << (allow ? "Approved" : "Denied") << " a material read.\n" << std::flush;
    }

    void search()
    {
        QTemporaryDir corpus;
        verify(corpus.isValid() && state.searchAvailable, "workspace search unavailable");
        const auto directory = QDir(corpus.path()).canonicalPath();
        writeFixture(QDir(directory).filePath("launch.txt"), "SEARCHMARKER\nApproval code: 62418\n");
        command(SessionAction::CreateWorkspace, {}, "Synthetic corpus");
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty(), "workspace was not created");
        command(SessionAction::SetWorkspaceRoot, workspace, directory);
        send("/search");
        control<QAbstractButton>("LoomAiRemoveAttachment");
        send("请先调用 search_workspace_text 工具查找字面文本 SEARCHMARKER。命中后必须再调用 read_workspace_file "
             "读取匹配文件的后续行。最后告诉我第二行的五位数字并注明文件名。");
        click("LoomAiApprove");
        const auto lookup = decide("SEARCHMARKER", true);
        const auto read = decide("launch.txt", true, "start-read-approval.png");
        const auto turn = completed();
        verify(lookup != read && hasEvent(turn, "decision_allowed", lookup) && hasEvent(turn, "decision_allowed", read) &&
               turn.answer.contains("62418") && !turn.searchMetadata.isEmpty(), "missing second read approval or read result");
        click("LoomAiSearchResults");
        auto* hits = control<QListWidget>("LoomAiWorkspaceSearchResultRows");
        verify(hits->count() == 1 && hits->item(0)->text().contains("launch.txt"), "unexpected workspace search result");
        control<QDialog>("LoomAiWorkspaceSearchResults")->reject();
        command(SessionAction::SetWorkspaceRoot, workspace, {});
        std::cout << "Approved workspace search and a separate read of the matching file.\n" << std::flush;
    }

    void question()
    {
        verify(state.questionAvailable, "question provider unavailable");
        send("/ask");
        send("先调用一次 ask_user_question，参数精确使用"
             R"({"questions":[{"id":"color","question":"你喜欢什么颜色？"}]})"
             "。不添加选项或额外字段。收到工具结果后只输出用户填写的答案，不再调用工具。");
        const auto pending = awaitTurn([](const auto& row) { return row.question.has_value(); }, "no question was asked");
        verify(pending.presetId == "user-question" && pending.question->questions.size() == 1 &&
               !visible<QPlainTextEdit>("LoomAiComposer"), "question did not pause the composer");
        control<QPlainTextEdit>("LoomAiQuestionCustomText")->setPlainText("蓝色");
        host.capture(QDir::current().filePath("start-question.png"));
        click("LoomAiSubmitQuestion");
        const auto result = completed();
        verify(result.runId == pending.runId && result.answer.contains("蓝"), "the pending question did not resume");
        std::cout << "Answered a question and resumed its original run.\n" << std::flush;
    }

    void skill()
    {
        QString version;
        for (const auto& preset : state.presets)
            if (skillCommandName(preset.id) == "loom.summary") version = preset.id;
        verify(!version.isEmpty(), "summary skill unavailable");
        send("/loom.summary");
        send("摘要这份虚构的活动记录。周一准备纸张，周二举办纸飞机比赛，周三公布获奖名单。");
        const auto turn = completed();
        verify(turn.presetId == version && std::any_of(turn.events.cbegin(), turn.events.cend(), [&](const auto& event) {
            return event.kind == "skill_activated" && event.text == version;
        }), "selected skill version was not activated");
        std::cout << "Activated the installed summary skill.\n" << std::flush;
    }

    template<class Port, class Snapshot>
    Snapshot projection(const char* key) const
    {
        Snapshot result;
        checked(host.service<Port>({key}).withService([&](Port& service) {
            auto subscription = service.watch([&](const Snapshot& value) { result = value; });
            verify(subscription && result.sessionId == state.selectedId, "stale session projection");
        }));
        return result;
    }

    void openResource(const QString& type)
    {
        const auto session = state.selectedId;
        command(SessionAction::Select);
        command(SessionAction::Select, session);
        auto* resource = control<QAbstractButton>("LoomAiTurnResource");
        verify(resource->property("resourceType").toString() == type, "wrong resource on a reopened turn");
        resource->click();
    }

    void exportedReport(const QString& expected)
    {
        QTemporaryDir exportDir;
        verify(exportDir.isValid() && !expected.trimmed().isEmpty(), "missing report or export directory");
        auto* dialog = control<QDialog>("LoomAiReportPreview");
        verify(!control<QTextBrowser>("LoomAiReportContent")->toPlainText().trimmed().isEmpty(), "empty report preview");
        click("LoomAiExportMarkdown");
        auto* picker = control<QFileDialog>("LoomAiReportPicker");
        const auto path = exportDir.filePath("result.md");
        picker->selectFile(path);
        const auto selection = picker->selectedFiles();
        verify(selection.size() == 1 && selection.first() == path, "export path outside the test directory");
        static_cast<QDialog*>(picker)->accept();
        QFile exported(path);
        verify(exported.open(QIODevice::ReadOnly) && QString::fromUtf8(exported.readAll()).trimmed() == expected.trimmed(),
               "exported report differs from the saved report");
        dialog->reject();
    }

    void children(const QString& preset, const QString& resource, QSet<QString> expected)
    {
        verify(std::any_of(state.presets.cbegin(), state.presets.cend(), [&](const auto& item) {
            return item.id == preset;
        }), "missing child report preset");
        send("/" + preset);
        send("虚构的活动方案如下。周日举办纸飞机展示，场地限容十人，已报名十二人，请简短评估。");
        const auto turn = completed();
        verify(turn.presetId == preset, "wrong child report preset");
        openResource(resource);
        const auto details = projection<SessionDetailsPort, SessionDetailsSnapshot>(sessionDetailsKey);
        auto* roles = control<QComboBox>("LoomAiChildRoles");
        verify(roles->count() == expected.size() && roles->count() == details.reports.size(), "missing child reports");
        for (int i = 0; i < roles->count(); ++i) {
            roles->setCurrentIndex(i);
            const auto& child = details.reports.at(i);
            verify(child.runId == turn.runId && !child.childId.isEmpty() && expected.remove(child.role) &&
                   child.status == "completed" && child.error.isEmpty() &&
                   !control<QTextBrowser>("LoomAiChildReportText")->toPlainText().trimmed().isEmpty(),
                   "incomplete or unrelated child report");
            click("LoomAiChildExport");
            exportedReport(child.report);
        }
        auto* dialog = control<QDialog>("LoomAiChildReports");
        verify(dialog->grab().save("start-" + preset + ".png"), "cannot capture child report");
        dialog->reject();
        std::cout << "Reopened and exported verified " << preset.toStdString() << " reports.\n" << std::flush;
    }

    void workflow()
    {
        send("/workflow");
        auto* names = control<QComboBox>("LoomAiWorkflowTemplate");
        const QString id = "requirements-coverage/v1";
        const int index = names->findData(id);
        verify(index >= 0, "requirements workflow is unavailable");
        names->setCurrentIndex(index);
        const QVector<WorkflowTextField> inputs{{"requirements", "允许登录。"}, {"proposal", "登录页允许登录。"}};
        const auto fields = control<QDialog>("LoomAiWorkflowEditor")->findChildren<QPlainTextEdit*>("LoomAiWorkflowInput");
        for (auto* field : fields)
            for (const auto& input : inputs)
                if (field->isVisible() && field->property("fieldId").toString() == input.id) field->setPlainText(input.text);
        click("LoomAiWorkflowStart");
        until([&] { return !visible<QDialog>("LoomAiWorkflowEditor"); }, "workflow form was not accepted");
        const auto turn = completed();
        verify(turn.presetId == "workflow-template", "workflow did not create its own turn");
        openResource("workflow");
        const auto saved = projection<WorkflowSessionPort, WorkflowSessionSnapshot>(workflowSessionKey);
        verify(saved.workflows.size() == 1, "expected one persisted workflow");
        const auto& result = saved.workflows.first();
        verify(validWorkflowIdentity(result.identity) && result.identity.templateId == id &&
               result.identity.owner.runId == turn.runId && result.identity.owner.conversationId == state.selectedId &&
               result.identity.inputSha256 == workflowInputDigest(id, inputs) && result.status == WorkflowStatus::Completed,
               "workflow result does not match the approved inputs");
        const QStringList order{"extract-requirements", "review-coverage", "publish-report"};
        auto* stages = control<QTreeWidget>("LoomAiWorkflowStages");
        verify(result.stages.size() == order.size() && stages->topLevelItemCount() == order.size(),
               "incomplete workflow timeline");
        for (int i = 0; i < result.stages.size(); ++i)
            verify(result.stages[i].status == WorkflowStatus::Completed && result.stages[i].id == order[i] &&
                   stages->topLevelItem(i)->data(0, Qt::UserRole).toString() == order[i],
                   "wrong workflow stage status or order");
        verify(control<QDialog>("LoomAiWorkflowStatus")->grab().save("start-workflow.png"), "cannot capture workflow status");
        click("LoomAiWorkflowReport");
        exportedReport(result.report);
        control<QDialog>("LoomAiWorkflowStatus")->reject();
        std::cout << "Completed all three workflow stages and exported the persisted report.\n" << std::flush;
    }

    InstalledHost& host;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> subscription;
};
}

void exerciseFeatures(InstalledHost& host, const QDir& packages)
{
    verify(packages.exists("loom_ai_agent.pluginpkg"), "enhanced checks require all eight installed packages");
    Features(host).exercise();
}
