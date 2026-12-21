#include "retry_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/retry_session.hpp>
#include <loom_ai/session.hpp>
#include <QAbstractButton>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <iostream>

namespace {
using namespace loom_ai::ports;
const QString first = "What is nine squared? Answer with digits only.";
const QString question = "Reply with only the number from the attached note.";
const QString draft = "PRIVATE_DRAFT_RETRY_813";
const QString attachment = "receipt.txt";

class RetryCases {
public:
    RetryCases(InstalledHost& host, const QDir& workspace, const QString& model, unsigned short port)
        : app(host), root(workspace), name(model), endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& port) {
            observer = port.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        until([&] { return observer && app.published<RetrySessionPort>(retrySessionKey); },
              "missing installed retry service");
    }

    void fail()
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(name);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "retry settings not saved");
        send(first);
        until([&] { return !state.busy && state.turns.size() == 1 && state.turns.first().answer.trimmed() == "81"; },
              "missing prior reply", 75000);
        send("/attach");
        auto* picker = control<QFileDialog>("LoomAiDocumentPicker");
        picker->selectFile(root.absoluteFilePath(attachment));
        static_cast<QDialog*>(picker)->accept();
        control<QAbstractButton>("LoomAiRemoveAttachment");
        send(question);
        control<QDialog>("LoomAiApproveAttachment");
        verify(control<QLabel>("LoomAiConfirmMessage")->text().contains(attachment), "wrong initial attachment");
        click("LoomAiApprove");
        until([&] { return !state.busy && state.turns.size() == 2 && !state.turns.last().error.isEmpty(); },
              "expected a failed second turn");
        verify(control<QAbstractButton>("LoomAiRetryTurn")->property("runId").toString() == state.turns.last().runId,
               "wrong retry run after failure");
        std::cout << "Stored a failed attachment turn in the original conversation.\n" << std::flush;
    }

    void reopen(bool confirm)
    {
        verify(state.sessions.size() == 1 && !root.exists(attachment), "unexpected session or live attachment");
        const auto id = state.sessions.first().id;
        settled(sessions.invoke([id](SessionPort& port) { return port.command({SessionAction::Select, id, {}}); }));
        verify(!state.busy && state.turns.size() == (confirm ? 2 : 3) && !state.turns[1].error.isEmpty(),
               "replaying the transcript changed a failed turn");
        if (confirm) {
            auto* editor = control<QPlainTextEdit>("LoomAiComposer");
            editor->setPlainText(draft);
            auto review = [&] {
                click("LoomAiRetryTurn");
                control<QDialog>("LoomAiRetryConsent");
                auto* prompt = control<QPlainTextEdit>("LoomAiRetryPrompt");
                const auto label = control<QLabel>("LoomAiConfirmMessage")->text();
                verify(prompt->isReadOnly() && prompt->toPlainText() == question && label.contains(attachment) &&
                       label.contains(name) && label.contains(endpoint) && !label.contains(draft),
                       "wrong retry confirmation scope");
            };
            review();
            click("LoomAiReject");
            verify(editor->toPlainText() == draft && !state.busy && state.turns.size() == 2,
                   "declined retry consumed the draft or created a run");
            review();
            app.capture("start-retry.png");
            verify(control<QDialog>("LoomAiRetryConsent")->grab().save("start-retry-consent.png"),
                   "cannot capture the retry confirmation");
            QFile marker(root.filePath("approved"));
            verify(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot mark confirmation");
            marker.close();
            click("LoomAiApprove");
            until([&] {
                return !state.busy && state.turns.size() == 3 && !state.turns.last().answer.isEmpty();
            }, "confirmed retry did not finish", 75000);
            verify(editor->toPlainText() == draft, "retry replaced the current draft");
        }
        const auto& result = state.turns.last();
        verify(result.runId != state.turns[1].runId && result.prompt == question &&
               result.answer.contains("84627019") && result.materialName == attachment &&
               !visible<QAbstractButton>("LoomAiRetryTurn"), "completed retry was duplicated or lost its snapshot");
        std::cout << (confirm ? "Confirmed one retry after declining. Preserved the draft." :
                     "Reopened the completed retry without re-execution.") << '\n' << std::flush;
    }

private:
    template<class T> T* visible(const char* name) const
    {
        for (auto* child : app.chat()->findChildren<T*>(QString::fromLatin1(name)))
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
    InstalledHost& app;
    QDir root;
    QString name, endpoint;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> observer;
};
}

void exerciseRetry(InstalledHost& host, const QDir& packages, const QDir& workspace, const QString& model,
                   unsigned short port, const QString& stage)
{
    verify(port && !model.isEmpty(), "missing retry audit input");
    if (stage == "--retry-failure") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
    }
    host.showChat();
    RetryCases test(host, workspace, model, port);
    if (stage == "--retry-failure") test.fail();
    else test.reopen(stage == "--retry-once");
}
