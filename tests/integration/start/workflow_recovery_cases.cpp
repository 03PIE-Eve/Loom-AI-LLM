#include "workflow_recovery_cases.hpp"
#include "../installed_host.hpp"
#include <loom_ai/retry_session.hpp>
#include <loom_ai/session.hpp>
#include <QAbstractButton>
#include <QDir>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QStandardPaths>
#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {
using namespace loom_ai::ports;
const QString prompt = "Summarize the note. Include its reference number.";
const QString fileName = "workflow-note.txt";
const QString answer = "Recovered reference 62483710952.";
const QString draft = "PRIVATE_WORKFLOW_DRAFT_807";

class WorkflowCases {
public:
    WorkflowCases(InstalledHost& host, QDir trial, QString model, unsigned short port)
        : host(host), root(std::move(trial)), model(std::move(model)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            observer = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        until([&] {
            return observer && state.agentAvailable && host.published<RetrySessionPort>(retrySessionKey) &&
                std::any_of(state.presets.cbegin(), state.presets.cend(), [](const auto& p) { return p.id == "material-workflow"; });
        }, "material workflow and retry services did not become available");
    }

    void submit(bool deny)
    {
        verify(!state.busy && state.sessions.isEmpty(), "unexpected prior conversation");
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model settings did not close");
        send("/material-workflow");
        send("/attach");
        auto* picker = control<QFileDialog>("LoomAiDocumentPicker");
        picker->setDirectory(root.path());
        picker->selectFile(root.filePath(fileName));
        static_cast<QDialog*>(picker)->accept();
        control<QAbstractButton>("LoomAiRemoveAttachment");
        send(prompt);
        const auto label = control<QLabel>("LoomAiConfirmMessage")->text();
        verify(label.contains(fileName) && label.contains(model) && label.contains(endpoint), "attachment scope changed");
        click("LoomAiApprove");
        verify(control<QLabel>("LoomAiToolSummary")->text().contains(fileName) && state.turns.size() == 1 &&
               state.turns.first().pendingActionId == "workflow-read" && state.turns.first().presetId == "material-workflow",
               "missing explicit workflow-read approval");
        if (deny) {
            click("LoomAiDenyTool");
            until([&] { return !state.busy && !state.turns.first().running; }, "denied workflow did not settle");
            verify(state.turns.first().answer.isEmpty(), "denied request unexpectedly completed");
            return;
        }
        mark("read-approved");
        click("LoomAiAllowTool");
        until([&] { return root.exists("summary-entered"); }, "summary did not reach the loopback fixture");
        verify(state.busy && state.turns.first().answer.isEmpty(), "workflow already settled");
        // Only this isolated test child exits. The parent observes the durable
        // journal and snapshot before starting a new host in the same trial.
        std::_Exit(86);
    }

    void retry(bool corrupted, bool cold)
    {
        verify(state.sessions.size() == 1 && !root.exists(fileName), "unexpected session or live source");
        const auto id = state.sessions.first().id;
        settled(sessions.invoke([id](SessionPort& s) { return s.command({SessionAction::Select, id, {}}); }));
        const int count = cold ? 3 : corrupted ? 1 : 2;
        verify(!state.busy && state.turns.size() == count && state.turns.first().answer.isEmpty(), "unexpected recovered state");
        if (!cold) {
            auto* editor = control<QPlainTextEdit>("LoomAiComposer");
            editor->setPlainText(draft);
            const auto review = [&] {
                auto* retry = control<QAbstractButton>("LoomAiRetryTurn");
                verify(retry->property("runId").toString() == state.turns.last().runId, "retry matched a stale attempt");
                retry->click();
                control<QDialog>("LoomAiRetryConsent");
                const auto* text = control<QPlainTextEdit>("LoomAiRetryPrompt");
                const auto label = control<QLabel>("LoomAiConfirmMessage")->text();
                verify(text->isReadOnly() && text->toPlainText() == prompt && label.contains(model) && label.contains(endpoint) &&
                       label.contains(fileName) && label.contains("material-workflow") && !label.contains(draft),
                       "incorrect recovery consent");
            };
            review();
            click("LoomAiReject");
            verify(!state.busy && state.turns.size() == count && editor->toPlainText() == draft, "declining a retry changed state");
            review();
            mark(corrupted ? "unknown-confirmed" : "recovery-confirmed");
            click("LoomAiApprove");
            until([&] {
                verify(!visible<QAbstractButton>("LoomAiAllowTool"), "recovery requested a second read");
                return !state.busy && state.turns.size() == count + 1 && !state.turns.last().running;
            }, "workflow retry did not settle");
            verify(editor->toPlainText() == draft, "workflow retry consumed a private draft");
        }
        const auto& turn = state.turns.last();
        verify(turn.prompt == prompt && turn.presetId == "material-workflow" && turn.materialName == fileName &&
               turn.pendingActionId.isEmpty(), "recovery changed workflow scope");
        if (corrupted)
            verify(!turn.error.isEmpty() && turn.answer.isEmpty(), "damaged receipt authorized a summary");
        else
            verify(turn.answer == answer && turn.error.isEmpty() && !visible<QAbstractButton>("LoomAiRetryTurn"),
                   "recovery did not complete exactly once");
    }

private:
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
    void mark(const QString& name)
    {
        QFile file(root.filePath(name));
        verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot mark explicit approval");
    }
    InstalledHost& host;
    QDir root;
    QString model, endpoint;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> observer;
};
} // namespace

void verifyWorkflowTrial(const QString& workspace)
{
    const auto path = QDir::cleanPath(workspace);
    const auto local = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    verify(QStandardPaths::isTestModeEnabled() && QFileInfo(path).canonicalFilePath() == path &&
           QDir(path).dirName().startsWith("wf-") && QDir::currentPath() == path &&
           QDir::cleanPath(qEnvironmentVariable("USERPROFILE")) == path && local.startsWith(path + "/") &&
           QDir(path).exists("private-workflow-test"), "not an isolated workflow recovery trial");
}

void exerciseWorkflowRecovery(InstalledHost& host, const QDir& packages, const QDir& root,
                              const QString& model, unsigned short port, const QString& stage)
{
    verifyWorkflowTrial(root.absolutePath());
    const QStringList stages{"--workflow-recovery-deny", "--workflow-recovery-crash", "--workflow-recovery-unknown",
                             "--workflow-recovery-resume", "--workflow-recovery-cold"};
    const auto index = stages.indexOf(stage);
    verify(index >= 0 && port && model == "synthetic-workflow", "unexpected workflow fixture");
    if (index < 2) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(root.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", {{"journalDir", root.filePath("journal")}});
        host.configureEntry("loom.ai.agent", {{"workflowDir", root.filePath("workflows")}});
    }
    host.showChat();
    WorkflowCases test(host, root, model, port);
    if (index < 2) test.submit(index == 0);
    else test.retry(index == 2, index == 4);
    std::cout << stage.toStdString() << " passed\n" << std::flush;
}
