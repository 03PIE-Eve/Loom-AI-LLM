#include "context_cases.hpp"
#include "../installed_host.hpp"
#include <loom_ai/auto_compaction.hpp>
#include <QAbstractButton>
#include <QDir>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class ContextAudit {
public:
    ContextAudit(InstalledHost& host, QDir profile)
        : host(host), profile(std::move(profile)), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& port) {
            listener = port.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        checked(host.service<SessionSummaryPort>({sessionSummaryKey}).withService([this](SessionSummaryPort& port) {
            summaryListener = port.watch([this](const SummarySnapshot& value) { summary = value; });
        }));
        verify(listener && summaryListener, "context projections are unavailable");
    }

    void configure(const QString& model, unsigned short port)
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port));
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "cannot save synthetic model");
    }

    void prefix(const QString& stage)
    {
        if (stage == "--auto-prefix-seed") {
            for (int n = 1; n <= 3; ++n) complete(n);
            ModelRoute route;
            checked(host.service<GatewayPort>(gatewayKey).withService([&](GatewayPort& port) { route = port.current(); }));
            auto policy = host.service<AutoCompactionSessionPort>({autoCompactionSessionKey});
            settled(policy.invoke([route](AutoCompactionSessionPort& service) {
                return service.setAutoCompaction(service.autoCompaction(route).historyId, route, true);
            }));
            complete(4);
        } else {
            verify(state.sessions.size() == 1, "unexpected session count");
            settled(sessions.invoke([id = state.sessions.first().id](SessionPort& port) {
                return port.command({SessionAction::Select, id});
            }));
            verify(summary.activeText == (stage == "--auto-prefix-verify" ? "merged" : "initial"),
                   "cold startup did not restore the correct summary");
            if (stage == "--auto-prefix-reuse") complete(5);
            else if (stage == "--auto-prefix-cancel") cancel();
            else if (stage == "--auto-prefix-merge") complete(6);
            else verify(stage == "--auto-prefix-verify", "unknown prefix phase");
        }
        verify(!summary.busy && !state.busy && summary.activeText == (state.turns.size() == 6 ? "merged" : "initial"),
               "incorrect active prefix after execution");
        for (int n = 0; n < state.turns.size(); ++n) {
            const auto& turn = state.turns.at(n);
            verify(turn.prompt == prompt(n + 1) && turn.answer == answer(n + 1) && !turn.agent,
                   "original question or answer changed");
        }
    }

#ifdef LOOM_AI_TEST_AGENT_CONTEXT
    void projection()
    {
        complete(1);
        complete(2);
        host.publishContextProbeAgent();
        wait([&] { return state.agentAvailable; }, "probe agent was not activated");
        switchInstalledAgentMode(true);
        send("/attach");
        auto* picker = control<QFileDialog>("LoomAiDocumentPicker");
        picker->selectFile(profile.filePath("sample.txt"));
        static_cast<QDialog*>(picker)->accept();
        send("A04_CONTEXT_MEASURED_817");
        click("LoomAiApprove");
        verify(control<QLabel>("LoomAiToolSummary")->text().contains("sample.txt"), "wrong approval scope");
        click("LoomAiAllowTool");
        wait([&] { return state.turns.size() == 3 && !state.busy; }, "Agent projection did not settle");
        const auto result = state.turns.last();
        verify(result.agent && result.answer == "A04_CONTEXT_GENERATED_817" && result.references.size() == 1,
               "Agent lost the authorized reference or generated answer");
    }
#endif

private:
    template<class T> T* visible(const char* id) const
    {
        for (auto* widget : host.chat()->findChildren<T*>(QString::fromLatin1(id)))
            if (widget->isVisible()) return widget;
        return nullptr;
    }
    void wait(const std::function<bool()>& ready, const char* reason) const
    {
        until([&] {
            if (auto* failure = visible<QLabel>("LoomAiError"); failure && !failure->text().isEmpty())
                throw std::runtime_error(failure->text().toStdString());
            if (!state.turns.isEmpty() && !state.turns.last().error.isEmpty())
                throw std::runtime_error(state.turns.last().error.toStdString());
            return ready();
        }, reason, 15000);
    }
    template<class T> T* control(const char* id) const
    {
        T* widget = nullptr;
        wait([&] { widget = visible<T>(id); return widget && widget->isEnabled(); }, id);
        return widget;
    }
    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    void send(const QString& text)
    {
        auto* editor = control<QPlainTextEdit>("LoomAiComposer");
        verify(!editor->isReadOnly(), "composer is read-only");
        editor->setPlainText(text);
        click("LoomAiSend");
    }
    static QString prompt(int n) { return QString("Synthetic question %1").arg(n); }
    static QString answer(int n) { return QString("Public reply %1").arg(n); }
    void complete(int n)
    {
        send(prompt(n));
        wait([&] { return state.turns.size() == n && !state.busy && state.turns.last().answer == answer(n); },
             "missing public answer");
    }

    void cancel()
    {
        const QString question = "Cancellation draft";
        send(question);
        wait([&] { return summary.busy && QFileInfo::exists(profile.filePath("held")); }, "no in-flight summary");
        auto* stop = control<QAbstractButton>("LoomAiStop");
        verify(stop->property("automaticSummary").toBool(), "stop points at a different operation");
        stop->click();
        QFile release(profile.filePath("release"));
        verify(release.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot release held summary");
        release.close();
        until([&] {
            auto* send = visible<QAbstractButton>("LoomAiSend");
            auto* message = visible<QLabel>("LoomAiError");
            return send && send->isEnabled() && !summary.busy && !stop->isVisible() &&
                   message && message->text().contains("已取消");
        }, "cancellation did not restore the composer");
        verify(state.turns.size() == 5 && visible<QPlainTextEdit>("LoomAiComposer")->toPlainText() == question,
               "stopping automatic compaction admitted or erased the draft");
    }

    InstalledHost& host;
    QDir profile;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    SummarySnapshot summary;
    std::unique_ptr<SessionSubscription> listener, summaryListener;
};
}

void exerciseContext(InstalledHost& host, const QDir& packages, const QDir& profile,
                     const QString& model, unsigned short port, const QString& stage)
{
    verify(port && model == "context-fixture", "expected a synthetic route");
    const bool agent = stage == "--agent-context";
    const bool fresh = agent || stage == "--auto-prefix-seed";
    if (fresh) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(profile.filePath("history"));
        if (agent) {
            host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
            host.install(packages.filePath("loom_ai_harness.pluginpkg"), "org.loom.ai.harness");
        }
    }
    for (const auto* id : {"llm", "session", "ui", "compaction"}) host.installed(QString("org.loom.ai.") + id);
    host.showChat();
    ContextAudit audit(host, profile);
    if (fresh) audit.configure(model, port);
    checked(host.service<GatewayPort>(gatewayKey).withService([&](GatewayPort& gateway) {
        const auto route = gateway.current();
        verify(!route.hasCredential && route.model == model &&
               route.endpoint == QString("http://127.0.0.1:%1/v1/chat/completions").arg(port),
               "the selected route is not the temporary loopback fixture");
    }));
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
    if (agent) audit.projection();
    else
#endif
        audit.prefix(stage);
    std::cout << stage.toStdString() << " passed.\n" << std::flush;
}
