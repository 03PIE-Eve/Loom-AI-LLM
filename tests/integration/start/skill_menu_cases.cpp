#include "skill_menu_cases.hpp"
#include "../installed_host.hpp"
#include <loom_ai/session.hpp>
#include <loom_ai/skill_routing.hpp>
#include <loom_ai/workspace_search_skill.hpp>
#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QStandardPaths>
#include <iostream>

namespace {
using namespace loom_ai::ports;
const QString older = "test.postmark@1.0.0", newer = "test.postmark@2.0.0";

class Skills {
public:
    Skills(InstalledHost& app, QDir directory)
        : host(app), root(directory), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& snapshot) { state = snapshot; });
        }));
        QFile fixture(root.filePath("questions.json"));
        verify(fixture.open(QIODevice::ReadOnly), "No skill questions");
        questions = QJsonDocument::fromJson(fixture.readAll()).object();
        verify(questions.size() == 6, "Invalid question set");
    }

    void active(const QString& model, unsigned short port)
    {
        until([&] { return !token(older).isEmpty() && !token(newer).isEmpty() && token("skill-routing") == "skill-routing"
                        && !token("loom.workspace-search-review@1.0.0").isEmpty(); }, "External skill versions unavailable");
        openInstalledModelSettings();
        get<QLineEdit>("LoomAiEndpoint")->setText(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port));
        get<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "Model settings not saved");
        attach("previous.md");
        send(question("seed"));
        get<QDialog>("LoomAiApproveAttachment");
        click("LoomAiApprove");
        settledTurn(1, "apricot");
        verify(!state.historyApproval.isEmpty(), "Seed did not create private history");
        attach("draft.md");
        auto* editor = get<QPlainTextEdit>("LoomAiComposer");
        editor->window()->activateWindow();
        editor->setFocus();
        until([&] { return editor->hasFocus(); }, "Composer focus not restored after attaching the draft");
        editor->insertPlainText(question("manual") + " /test.postmark");
        auto* choices = get<QListWidget>("LoomAiComposerMenu");
        verify(choices->count() == 2, "Ambiguous slash command lost a version");
        for (int row = 0; row < 2; ++row) {
            const auto revision = row == 0 ? older : newer;
            const auto* item = choices->item(row);
            verify(item->data(Qt::UserRole) == "preset:" + token(revision) && item->text().contains(revision),
                   "Version not identified in the command list");
        }
        choices->setCurrentRow(0);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        auto* scope = get<QLabel>("LoomAiSkillScope");
        verify(scope->textFormat() == Qt::PlainText && scope->toolTip() == token(older) && scope->text().contains(older)
               && editor->toPlainText().trimmed() == question("manual"), "Manual activation changed draft or revision");
        preserveDraft();
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        host.capture("start-text-skill.png");
        click("LoomAiSend");
        settledTurn(2, "Coppervane");
        verify(state.turns.last().presetId == token(older), "Manual selection switched revisions");
        preserveDraft();

        click("LoomAiMore");
        auto* menu = get<QMenu>("LoomAiActions");
        auto* presets = menu->findChild<QMenu*>("LoomAiPresets");
        QAction* route = nullptr;
        if (presets) for (auto* action : presets->actions()) if (action->data() == "skill-routing") route = action;
        verify(route && route->isEnabled(), "No auto-routing menu action with draft attached");
        route->trigger();
        menu->close();
        verify(scope->text().contains("可直接回答") && scope->text().contains("3 项技能"), "Direct fallback not disclosed");
        click("LoomAiShowSkillVersions");
        auto* versions = get<QPlainTextEdit>("LoomAiSkillVersions");
        const auto text = versions->toPlainText();
        const QStringList names{"loom.summary@1.0.0", older, newer};
        verify(versions->isReadOnly() && text == names.join('\n') && scope->toolTip() == text,
               "Missing revision or a non-text skill in routing candidates");
        preserveDraft();
        QJsonObject binding;
        for (const auto& name : names) binding[name] = token(name);
        QFile proof(root.filePath("versions.json"));
        verify(proof.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
               proof.write(QJsonDocument(binding).toJson()) > 0 && proof.flush(), "Cannot save disclosure proof");
        proof.close();
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        host.capture("start-text-routing.png");
        click("LoomAiShowSkillVersions");
        send(question("activate"));
        settledTurn(3, "Brindlewick");
        preserveDraft();
        send(question("ordinary"));
        settledTurn(4, "56");
        preserveDraft();
        send(question("invalid"));
        until([&] { return !state.busy && state.turns.size() == 5 && !state.turns.last().error.isEmpty(); },
              "Two calls were not rejected");
        preserveDraft();
        verifyTranscript(binding);
        switchInstalledAgentMode(false);
        verify(!visible<QLabel>("LoomAiSkillScope"), "Scope remained after returning to direct mode");
        send("Do not send the draft");
        verify(get<QLabel>("LoomAiConfirmMessage")->text().contains("draft.md"),
               "Direct mode lost draft attachment or its consent");
        click("LoomAiReject");
        verify(!state.busy && state.turns.size() == 5, "Rejected draft was sent");
    }

    void cold()
    {
        until([&] { return !token("loom.summary@1.0.0").isEmpty() && state.sessions.size() == 1; },
              "Missing conversation or built-in skill");
        verify(token(older).isEmpty() && token(newer).isEmpty(), "Removed skills still offered");
        const auto id = state.sessions.first().id;
        settled(sessions.invoke([id](SessionPort& port) { return port.command({SessionAction::Select, id}); }));
        QFile proof(root.filePath("versions.json"));
        verify(proof.open(QIODevice::ReadOnly), "Missing frozen skill identifiers");
        verifyTranscript(QJsonDocument::fromJson(proof.readAll()).object());
        verify(!visible<QAbstractButton>("LoomAiRemoveAttachment") && !visible<QAbstractButton>("LoomAiStop"),
               "Cold open reattached the draft or started a run");
        host.capture("start-text-skills-cold.png");
    }

    void basic()
    {
        until([&] { return !state.agentAvailable && state.presets.isEmpty() && !installedAgentMode().offered; },
              "A routing mode remained without Agent and Harness");
        settled(sessions.invoke([](SessionPort& port) { return port.command({SessionAction::Select, {}}); }));
        send(question("basic"));
        settledTurn(1, "41");
        verify(!state.turns.first().agent && state.turns.first().presetId.isEmpty(), "Direct chat required routing");
    }

private:
    QString token(const QString& name) const
    {
        for (const auto& option : state.presets)
            if (option.id == name || skillRouteName(option.id) == name) return option.id;
        return {};
    }
    QString question(const QString& id) const { return questions.value(id).toString(); }
    void verifyTranscript(const QJsonObject& binding) const
    {
        verify(!state.busy && state.turns.size() == 5, "Unexpected saved run count");
        for (int i = 1; i < 5; ++i) {
            const auto& turn = state.turns[i];
            verify(turn.agent && turn.materialName.isEmpty() && turn.references.isEmpty() &&
                   turn.presetId == (i == 1 ? binding.value(older).toString() : "skill-routing"),
                   "Draft sent to a skill or wrong saved version");
            QStringList actual;
            for (const auto& event : turn.events)
                if (event.kind.startsWith("skill_")) actual << event.kind + "=" + event.text;
            QStringList expected;
            if (i == 1) expected << "skill_activated=" + binding.value(older).toString();
            if (i == 2) expected << "skill_selected=" + binding.value(newer).toString()
                                 << "skill_activated=" + binding.value(newer).toString();
            if (i == 3) expected << "skill_direct=";
            verify(actual == expected, "Wrong saved skill event or version");
        }
    }
    template<class T> T* visible(const char* name) const
    {
        if (auto* page = host.chat()) for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
            if (item->isVisible()) return item;
        return nullptr;
    }
    template<class T> T* get(const char* name) const
    {
        T* result = nullptr;
        until([&] { result = visible<T>(name); return result && result->isEnabled(); }, name);
        return result;
    }
    void click(const char* id) const { get<QAbstractButton>(id)->click(); }
    void send(const QString& text) const
    {
        get<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }
    void attach(const QString& name) const
    {
        send("/attach");
        auto* picker = get<QFileDialog>("LoomAiDocumentPicker");
        picker->selectFile(root.filePath(name));
        static_cast<QDialog*>(picker)->accept();
        verify(get<QAbstractButton>("LoomAiRemoveAttachment")->text().contains(name), "Document did not attach");
    }
    void preserveDraft() const
    {
        const auto text = get<QLabel>("LoomAiSkillScope")->text();
        verify(text.contains("仅发送本轮输入的文字") && text.contains("保留在草稿") &&
               get<QAbstractButton>("LoomAiRemoveAttachment")->text().contains("draft.md"),
               "Skill scope omitted the retained document");
    }
    void settledTurn(int count, const QString& answer) const
    {
        until([&] {
            if (state.turns.size() != count || state.busy) return false;
            const auto& turn = state.turns.last();
            if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
            return turn.answer == answer;
        }, "Skill menu turn did not settle");
    }
    InstalledHost& host;
    QDir root;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    QJsonObject questions;
    std::unique_ptr<SessionSubscription> listener;
};
}

void verifySkillTrial(const QString& path)
{
    const auto local = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    verify(QStandardPaths::isTestModeEnabled() && QFileInfo(path).canonicalFilePath() == path &&
           QDir(path).dirName().startsWith("sm-") && QDir::currentPath() == path &&
           QDir::cleanPath(qEnvironmentVariable("USERPROFILE")) == path && local.startsWith(path + "/") &&
           QDir(path).exists("questions.json"), "Skill menu audit needs an isolated profile");
}

void exerciseSkillMenu(InstalledHost& host, const QDir& packages, const QDir& root,
                       const QString& model, unsigned short port, const QString& stage)
{
    verify(port && model == "synthetic-skill-menu", "Unexpected fixture route");
    if (stage == "--skill-menu-active") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(root.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", {{"journalDir", root.filePath("journal")}});
        host.configureEntry("loom.ai.agent", {{"skillsDir", root.filePath("skills")}});
    } else if (stage == "--skill-menu-basic") {
        host.setEnabled("org.loom.ai.agent", false);
        host.setEnabled("org.loom.ai.harness", false);
    } else verify(stage == "--skill-menu-cold", "Unknown skill menu phase");
    host.showChat();
    Skills skills(host, root);
    if (stage == "--skill-menu-active") skills.active(model, port);
    else if (stage == "--skill-menu-cold") skills.cold();
    else skills.basic();
    std::cout << stage.toStdString() << " passed\n" << std::flush;
}
