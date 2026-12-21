#include "search_retention_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/session.hpp>
#include <loom_ai/workspace_search_retention.hpp>
#include <QAbstractButton>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QTreeWidget>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class SearchRetention {
public:
    SearchRetention(InstalledHost& app, QDir profile, QString selected, unsigned short port)
        : host(app), root(std::move(profile)), model(std::move(selected)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey}))
    {
        host.service<WorkspaceSearchRetentionPort>({workspaceSearchRetentionKey});
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        QFile fixture(root.filePath("request.json"));
        verify(fixture.open(QIODevice::ReadOnly), "missing search fixture");
        const auto config = QJsonDocument::fromJson(fixture.readAll()).object();
        prompt = config["prompt"].toString();
        needle = config["needle"].toString();
        last = config["last"].toString();
        verify(!prompt.isEmpty() && !needle.isEmpty() && last.contains(needle), "invalid search fixture");
        wait([&] { return listener && state.agentAvailable && state.searchAvailable; }, "search not ready");
    }

    void exercise()
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        wait([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "could not save synthetic route");

        command({SessionAction::CreateWorkspace, {}, "Ordinary search"});
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty() && state.sessions.isEmpty(), "not a fresh workspace");
        command({SessionAction::SetWorkspaceRoot, workspace, QDir(root.filePath("corpus")).canonicalPath()});
        click("LoomAiFiles");
        auto* tree = control<QTreeWidget>("loomAiFileTree");
        QTreeWidgetItem* north = nullptr;
        wait([&] {
            for (auto* item : tree->findItems("north", Qt::MatchExactly | Qt::MatchRecursive))
                if (item->data(0, Qt::UserRole).toString() == "north") north = item;
            return north != nullptr;
        }, "north not listed");
        tree->setCurrentItem(north);
        send("/search");
        verify(control<QAbstractButton>("LoomAiRemoveAttachment")->accessibleName().contains("north"),
               "explicit search did not retain selected directory");
        send(prompt);
        control<QDialog>("LoomAiApproveAttachment");
        const auto scope = control<QLabel>("LoomAiConfirmMessage")->text();
        verify(scope.contains("north") && scope.contains(endpoint) && scope.contains(model) &&
               !visible<QDialog>("LoomAiApproveSearchSkill"), "unexpected search consent");
        click("LoomAiApprove");
        wait([&] { return state.turns.size() == 1 && !state.turns.first().pendingActionId.isEmpty(); },
             "no search approval");
        const auto turn = state.turns.first();
        const auto text = control<QLabel>("LoomAiToolSummary")->text();
        verify(turn.agent && turn.presetId == workspaceSearchPreset && text.contains(turn.pendingActionSummary) &&
               text.contains(needle) && text.contains("north") && text.contains(model) && text.contains(endpoint) &&
               !text.contains("south") && !visible<QAbstractButton>("LoomAiRetainWorkspaceReadArtifact"),
               "wrong query, provider or permission");
        QFile checkpoint(root.filePath("approved.json"));
        const auto bytes = QJsonDocument(QJsonObject{{"run", turn.runId}, {"action", turn.pendingActionId},
                                                   {"workspace", workspace}}).toJson(QJsonDocument::Compact);
        verify(checkpoint.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
               checkpoint.write(bytes) == bytes.size() && checkpoint.flush(), "approval marker failed");
        checkpoint.close();
        click("LoomAiAllowTool");
        wait([&] {
            verify(state.turns.size() == 1 && (state.turns.first().pendingActionId.isEmpty() ||
                   state.turns.first().pendingActionId == turn.pendingActionId), "unexpected second tool");
            return !state.busy && !state.turns.first().running;
        }, "search did not settle");
        inspect("live");
    }

    void reopen(bool corrupt)
    {
        verify(state.sessions.size() == 1, "unexpected session count");
        command({SessionAction::Select, state.sessions.first().id});
        wait([&] { return !state.busy && state.turns.size() == 1; }, "no saved turn");
        inspect(corrupt ? "corrupt" : "cold");
    }

private:
    void inspect(const QString& phase)
    {
        const auto turn = state.turns.first();
        const auto meta = QJsonDocument::fromJson(turn.searchMetadata.toUtf8()).object();
        verify(turn.agent && turn.presetId == workspaceSearchPreset && turn.answer == "verified" &&
               turn.hasSearchArtifact && !turn.cancelled && turn.pendingActionId.isEmpty() && turn.references.isEmpty() &&
               meta["query"] == needle && meta["directory"] == "north" && meta["truncated"].toBool() &&
               meta["hits"].toArray().size() == 20 && !turn.searchMetadata.contains(last) &&
               !visible<QAbstractButton>("LoomAiAllowTool") && !visible<QAbstractButton>("LoomAiStop"),
               "expected one truncated projection with an independent local artifact");

        const bool corrupt = phase == "corrupt";
        auto output = std::make_shared<WorkspaceSearchArtifact>();
        const auto task = sessions.invoke([session = state.selectedId, run = turn.runId, output](SessionPort& service) {
            return service.openSearchArtifact(session, run, output);
        });
        until([&] { return task.isReady(); }, "artifact lookup timed out");
        verify(task.tryResult()->hasValue() == !corrupt, "artifact status mismatch");
        if (!corrupt) {
            const auto data = QJsonDocument::fromJson(output->body).object();
            verify(workspaceSearchArtifactDigest(output->body) == output->sha256 && data["kind"] == "literal" &&
                   !data["truncated"].toBool() && data["hits"].toArray().size() == 24 &&
                   data["hits"].toArray().last().toObject()["excerpt"] == last, "invalid local result");
        }
        click("LoomAiSearchResults");
        auto* rows = control<QListWidget>("LoomAiWorkspaceSearchResultRows");
        verify(rows->count() == (corrupt ? 20 : 24), "wrong number of visible hits");
        for (int i = 0; i < rows->count(); ++i)
            verify(rows->item(i)->text().contains("north/entry.txt"), "wrong result directory");
        if (corrupt) {
            verify(!visible<QPlainTextEdit>("LoomAiWorkspaceSearchResultExcerpt"), "corrupt artifact was displayed");
            control<QDialog>("LoomAiWorkspaceSearchResults")->reject();
            return;
        }
        rows->setCurrentRow(23);
        auto* excerpt = control<QPlainTextEdit>("LoomAiWorkspaceSearchResultExcerpt");
        verify(excerpt->isReadOnly() && excerpt->toPlainText() == last, "omitted hit not visible locally");
        host.capture("start-search-retention-" + phase + ".png");
        click("LoomAiOpenWorkspaceSearchMatch");
        auto* preview = control<QPlainTextEdit>("loomAiFilePreview");
        wait([&] {
            return preview->isReadOnly() && preview->textCursor().blockNumber() == 25 &&
                   preview->textCursor().selectedText() == needle;
        }, "Files did not open the actual omitted match");
    }

    template<class T> T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(id)))
                if (item->isVisible()) return item;
        return nullptr;
    }
    void wait(const std::function<bool()>& ready, const char* message) const
    {
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            if (!state.turns.isEmpty() && !state.turns.first().error.isEmpty())
                throw std::runtime_error(state.turns.first().error.toStdString());
            return ready();
        }, message, 15000);
    }
    template<class T> T* control(const char* id) const
    {
        T* found = nullptr;
        wait([&] { found = visible<T>(id); return found && found->isEnabled(); }, id);
        return found;
    }
    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    void send(const QString& text) const
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }
    void command(SessionCommand cmd)
    {
        settled(sessions.invoke([cmd](SessionPort& port) { return port.command(cmd); }));
    }

    InstalledHost& host;
    QDir root;
    QString model, endpoint, prompt, needle, last;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exerciseSearchRetention(InstalledHost& host, const QDir& packages, const QDir& profile,
                             const QString& model, unsigned short port, const QString& stage)
{
    const bool fresh = stage == "--search-retention-approve";
    verify(port && !model.isEmpty() && (fresh || stage == "--search-retention-reopen" ||
           stage == "--search-retention-corrupt"), "invalid retention stage");
    if (fresh) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(profile.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", QJsonObject{{"journalDir", profile.filePath("journal")}});
    }
    for (const auto* id : {"llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials"})
        host.installed(QString("org.loom.ai.") + id);
    host.showChat();
    SearchRetention test(host, profile, model, port);
    if (fresh) test.exercise();
    else test.reopen(stage.endsWith("-corrupt"));
    std::cout << stage.toStdString() << " passed.\n" << std::flush;
}
