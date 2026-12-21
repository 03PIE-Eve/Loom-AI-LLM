#include "search_skill_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/skill_routing.hpp>
#include <loom_ai/workspace_search_skill_session.hpp>
#include <QAbstractButton>
#include <QAction>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTreeWidget>
#include <iostream>

namespace {
using namespace loom_ai::ports;
const QString revision = "loom.workspace-search-review@1.0.0";
const QString filesId = "org.loom.ai.tool.files";

class SearchSkill {
public:
    SearchSkill(InstalledHost& app, QDir profile, QString selected, unsigned short port)
        : host(app), root(std::move(profile)), model(std::move(selected)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey})),
          skills(host.service<WorkspaceSearchSkillSessionPort>({workspaceSearchSkillSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        QFile prompts(root.filePath("questions.json"));
        verify(prompts.open(QIODevice::ReadOnly), "missing synthetic questions");
        const auto object = QJsonDocument::fromJson(prompts.readAll()).object();
        seed = object["seed"].toString();
        prompt = object["skill"].toString();
        verify(!seed.isEmpty() && !prompt.isEmpty(), "invalid synthetic questions");
        until([&] {
            if (!listener || !state.agentAvailable || !state.searchAvailable || generation().isEmpty()) return false;
            for (const auto& preset : state.presets)
                if (skillRouteName(preset.id) == revision) token = preset.id;
            return isWorkspaceSearchSkillPreset(token);
        }, "search skill was not published by the installed plugins");
    }

    void exercise(const QString& stage)
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "could not save the audit route");
        command({SessionAction::CreateWorkspace, {}, "Skill corpus"});
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty() && state.sessions.isEmpty(), "expected a new workspace");
        command({SessionAction::SetWorkspaceRoot, workspace, QDir(root.filePath("corpus")).canonicalPath()});
        editor()->setPlainText(seed);
        click("LoomAiSend");
        wait([&] { return !state.busy && state.turns.size() == 1; }, "no synthetic seed reply");
        verify(!state.turns.first().agent && state.turns.first().answer == "amber", "missing private history sentinel");
        selectSkill();
        editor()->setPlainText(prompt);
        consent();
        click("LoomAiReject");
        wait([&] { return !visible<QDialog>("LoomAiApproveSearchSkill"); }, "declined disclosure remained open");
        verify(!state.busy && state.turns.size() == 1 && editor()->toPlainText() == prompt,
               "declining the scope changed the draft or launched the skill");
        consent();
        if (stage == "--search-skill-expire") {
            host.setEnabled(filesId, false);
            until([&] { return !visible<QDialog>("LoomAiApproveSearchSkill") && generation().isEmpty(); },
                  "disclosure continued after Files retired");
            auto* draft = visible<QPlainTextEdit>("LoomAiComposer");
            verify(!state.busy && state.turns.size() == 1 && draft && draft->toPlainText() == prompt,
                   "expired consent dispatched or destroyed the draft");
            return;
        }
        const bool approve = stage == "--search-skill-approve";
        if (approve) host.capture("start-search-skill-disclosure.png");
        mark("consent.json", {{"preset", token}, {"generation", generation()}, {"workspace", workspace}});
        click("LoomAiApprove");
        wait([&] {
            if (state.turns.size() < 2) return false;
            verify(state.turns.last().running, "the search skill ended without a tool approval");
            return !state.turns.last().pendingActionId.isEmpty();
        }, "missing search skill approval");
        const auto turn = state.turns.last();
        const auto text = control<QLabel>("LoomAiToolSummary")->text();
        verify(turn.agent && turn.presetId == token && turn.pendingActionSummary.contains(revision)
               && text.contains(turn.pendingActionSummary) && text.contains("LoomWorkspaceSkillNeedle")
               && text.contains("north") && !text.contains("south") && !text.contains("74395612") &&
               text.contains(model) && text.contains(endpoint) && !visible<QAbstractButton>("LoomAiRetainWorkspaceReadArtifact"),
               "tool approval did not preserve the reviewed skill and literal search scope");
        if (approve) host.capture("start-search-skill-tool.png");
        mark("action.json", {{"run", turn.runId}, {"action", turn.pendingActionId}, {"allow", approve}});
        if (stage == "--search-skill-revoke") host.disableEntry("loom.ai.tool.files");
        else click(approve ? "LoomAiAllowTool" : "LoomAiDenyTool");
        until([&] {
            if (approve) checkUi();
            return !state.busy && state.turns.size() == 2 && !state.turns.last().running &&
                   state.turns.last().pendingActionId.isEmpty();
        }, "search skill did not settle", 85000);
        verify(!visible<QAbstractButton>("LoomAiAllowTool"), "settled search still offers approval");
        const auto expired = sessions.invoke([turn](SessionPort& service) {
            return service.answer(turn.runId, turn.pendingActionId, true);
        });
        until([&] { return expired.isReady(); }, "stale decision request did not settle");
        verify(!expired.tryResult()->hasValue(), "a completed, denied or revoked approval was replayed");
        if (approve) checkResult();
        else {
            const auto& saved = state.turns.last();
            verify(saved.cancelled && saved.answer.isEmpty() && saved.searchMetadata.isEmpty() &&
                   !saved.hasSearchArtifact && saved.references.isEmpty(), "unapproved search disclosed a result");
        }
    }

    void reopen()
    {
        verify(state.sessions.size() == 1, "unexpected number of skill sessions after restart");
        command({SessionAction::Select, state.sessions.first().id, {}});
        wait([&] { return !state.busy && state.turns.size() == 2; }, "skill did not reopen");
        verify(!visible<QAbstractButton>("LoomAiAllowTool") && !visible<QAbstractButton>("LoomAiStop"),
               "cold open replayed approval or model activity");
        checkResult();
        click("LoomAiSearchResults");
        auto* list = control<QListWidget>("LoomAiWorkspaceSearchResultRows");
        verify(list->count() == 20 && !visible<QPlainTextEdit>("LoomAiWorkspaceSearchResultExcerpt"),
               "cold results contained an extended artifact or unexpected row count");
        for (int i = 0; i < list->count(); ++i)
            verify(list->item(i)->text().contains("north/entry.md"), "reopened an out-of-scope hit");
        host.capture("start-search-skill-reopen.png");
        control<QDialog>("LoomAiWorkspaceSearchResults")->reject();
    }

private:
    QString generation() const
    {
        QString value;
        checked(skills.withService([&](WorkspaceSearchSkillSessionPort& source) { value = source.generation(); }));
        return value;
    }

    void selectSkill()
    {
        click("LoomAiFiles");
        auto* tree = control<QTreeWidget>("loomAiFileTree");
        QTreeWidgetItem* north = nullptr;
        wait([&] {
            for (auto* item : tree->findItems("north", Qt::MatchExactly | Qt::MatchRecursive))
                if (item->data(0, Qt::UserRole).toString() == "north") north = item;
            return north != nullptr;
        }, "missing north directory");
        tree->setCurrentItem(north);
        click("LoomAiMore");
        auto* menu = control<QMenu>("LoomAiActions");
        QAction* choice = nullptr;
        for (auto* item : menu->findChildren<QAction*>("LoomAiWorkspaceSearchSkill"))
            if (item->data().toString() == token) choice = item;
        verify(choice && choice->isEnabled() && choice->toolTip() == token && choice->text().contains(revision),
               "no explicit activation for the selected skill revision");
        choice->trigger();
        menu->close();
        verify(control<QAbstractButton>("LoomAiRemoveAttachment")->accessibleName().contains("north"),
               "skill did not retain the selected directory");
    }

    void consent() const
    {
        click("LoomAiSend");
        const auto* dialog = control<QDialog>("LoomAiApproveSearchSkill");
        const auto text = control<QLabel>("LoomAiConfirmMessage")->text();
        verify(dialog->toolTip() == token && text.contains(revision) && text.contains("north") &&
               text.contains(model) && text.contains(endpoint) && text.contains("仅发送本轮") &&
               text.contains("单独批准") && text.contains("不能读取原文件") && !visible<QDialog>("LoomAiHistoryConsent"),
               "disclosure did not identify the exact revision, scope, limitations and route");
    }

    void checkResult() const
    {
        const auto& saved = state.turns.last();
        const auto metadata = QJsonDocument::fromJson(saved.searchMetadata.toUtf8()).object();
        verify(saved.agent && saved.presetId == token && saved.answer.contains("74395612") && !saved.cancelled &&
               saved.error.isEmpty() && saved.references.isEmpty() && saved.pendingActionId.isEmpty() &&
               !saved.hasSearchArtifact && metadata["truncated"].toBool() && metadata["hits"].toArray().size() == 20,
               "skill did not retain exactly the compact authorized results");
    }

    void mark(const QString& name, QJsonObject row) const
    {
        QFile file(root.filePath(name));
        const auto data = QJsonDocument(row).toJson(QJsonDocument::Compact);
        verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(data) == data.size() && file.flush(),
               "could not record the UI authorization boundary");
    }

    template<class T> T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(id)))
                if (item->isVisible()) return item;
        return nullptr;
    }

    void checkUi() const
    {
        if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
            throw std::runtime_error(error->text().toStdString());
        if (!state.turns.isEmpty() && !state.turns.last().error.isEmpty())
            throw std::runtime_error(state.turns.last().error.toStdString());
    }

    void wait(const std::function<bool()>& done, const char* message) const
    {
        until([&] { checkUi(); return done(); }, message, 15000);
    }

    template<class T> T* control(const char* id) const
    {
        T* result = nullptr;
        wait([&] { result = visible<T>(id); return result && result->isEnabled(); }, id);
        return result;
    }

    QPlainTextEdit* editor() const { return control<QPlainTextEdit>("LoomAiComposer"); }
    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    void command(SessionCommand cmd)
    {
        settled(sessions.invoke([cmd](SessionPort& port) { return port.command(cmd); }));
    }

    InstalledHost& host;
    QDir root;
    QString model, endpoint, seed, prompt, token;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<WorkspaceSearchSkillSessionPort> skills;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exerciseSearchSkill(InstalledHost& host, const QDir& packages, const QDir& workspace,
                         const QString& model, unsigned short port, const QString& stage)
{
    const bool reopen = stage == "--search-skill-reopen";
    verify(port && !model.isEmpty() && (reopen || stage == "--search-skill-approve" || stage == "--search-skill-deny" ||
           stage == "--search-skill-expire" || stage == "--search-skill-revoke"), "invalid skill stage");
    if (!reopen) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), filesId);
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", QJsonObject{{"journalDir", workspace.filePath("journal")}});
    }
    for (const auto* id : {"llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials"})
        host.installed(QString("org.loom.ai.") + id);
    host.showChat();
    SearchSkill test(host, workspace, model, port);
    if (reopen) test.reopen();
    else test.exercise(stage);
    std::cout << stage.toStdString() << " passed.\n" << std::flush;
}
