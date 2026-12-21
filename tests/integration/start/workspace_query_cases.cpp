#include "workspace_query_cases.hpp"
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
#include <QTextBlock>
#include <QTreeWidget>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class WorkspaceQuery {
public:
    WorkspaceQuery(InstalledHost& app, QDir profile, QString id, unsigned short port)
        : host(app), root(std::move(profile)), model(std::move(id)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey}))
    {
        QFile request(root.filePath("request.json"));
        verify(request.open(QIODevice::ReadOnly), "missing workspace query fixture");
        fixture = QJsonDocument::fromJson(request.readAll()).object();
        verify(!value("prompt").isEmpty() && !value("query").isEmpty(), "empty query");
        checked(sessions.withService([this](SessionPort& service) {
            subscription = service.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        wait([&] { return subscription && state.agentAvailable && state.searchAvailable; }, "search not ready");
    }

    void exercise()
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        wait([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "cannot save the loopback endpoint");
        command({SessionAction::CreateWorkspace, {}, "Synthetic queries"});
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty() && state.sessions.isEmpty(), "expected a new workspace");
        command({SessionAction::SetWorkspaceRoot, workspace, QDir(root.filePath("corpus")).canonicalPath()});
        click("LoomAiFiles");
        auto* tree = control<QTreeWidget>("loomAiFileTree");
        QTreeWidgetItem* directory = nullptr;
        wait([&] {
            for (auto* item : tree->findItems("north", Qt::MatchExactly | Qt::MatchRecursive))
                if (item->data(0, Qt::UserRole).toString() == "north") directory = item;
            return directory != nullptr;
        }, "missing authorized directory");
        tree->setCurrentItem(directory);
        send("/search");
        verify(control<QAbstractButton>("LoomAiRemoveAttachment")->accessibleName().contains("north"),
               "the explicit search scope did not follow the selected directory");
        send(value("prompt"));
        control<QDialog>("LoomAiApproveAttachment");
        const auto label = control<QLabel>("LoomAiConfirmMessage")->text();
        verify(label.contains("north") && label.contains(endpoint) && label.contains(model) &&
               !visible<QDialog>("LoomAiApproveSearchSkill"), "wrong initial approval");
        click("LoomAiApprove");
        const auto search = decide({}, value("deny") != "search");
        if (fixture["read"].toBool()) decide(search, value("deny") != "read");
        wait([&] { return state.turns.size() == 1 && !state.busy && !state.turns.first().running; },
             "query did not settle");
        inspect();
    }

    void reopen()
    {
        verify(state.sessions.size() == 1, "history was not isolated to one conversation");
        command({SessionAction::Select, state.sessions.first().id});
        wait([&] { return state.turns.size() == 1 && !state.busy; }, "no saved query");
        inspect();
    }

private:
    SessionTurn decide(const SessionTurn& search, bool allow)
    {
        const bool read = !search.runId.isEmpty();
        wait([&] {
            if (state.turns.isEmpty()) return false;
            const auto& turn = state.turns.first();
            verify(state.turns.size() == 1 && turn.running, "query ended before the requested approval");
            return !turn.pendingActionId.isEmpty() && turn.pendingActionId != search.pendingActionId;
        }, "missing tool approval");
        const auto turn = state.turns.first();
        const auto scope = control<QLabel>("LoomAiToolSummary")->text();
        verify(turn.presetId == workspaceSearchPreset && scope.contains(turn.pendingActionSummary) &&
               scope.contains("north") && !scope.contains("south") && scope.contains(endpoint) && scope.contains(model),
               "incorrect run, folder, model or endpoint on approval");
        if (read) {
            verify(turn.runId == search.runId && scope.contains(value("file")) && scope.contains("起始行：3") &&
                   scope.contains("摘要一致"), "read was not bound to the selected match");
            auto* retain = visible<QAbstractButton>("LoomAiRetainWorkspaceReadArtifact");
            verify(!retain || !retain->isChecked(), "retaining an original must be opt-in");
        } else {
            verify(scope.contains(value("query")) && (value("include").isEmpty() || scope.contains(value("include"))) &&
                   !visible<QAbstractButton>("LoomAiRetainWorkspaceReadArtifact"), "query scope changed");
        }
        // The audit server must see this decision before accepting any later measurement or generation.
        QFile marker(root.filePath(read ? "read.json" : "search.json"));
        const auto bytes = QJsonDocument(QJsonObject{{"run", turn.runId}, {"action", turn.pendingActionId},
            {"workspace", state.selectedWorkspaceId}, {"allow", allow}}).toJson(QJsonDocument::Compact);
        verify(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly) && marker.write(bytes) == bytes.size() &&
               marker.flush(), "could not checkpoint independent approval");
        marker.close();
        click(allow ? "LoomAiAllowTool" : "LoomAiDenyTool");
        return turn;
    }

    void inspect()
    {
        const auto turn = state.turns.first();
        const bool extended = fixture["extended"].toBool();
        verify(turn.agent && turn.presetId == workspaceSearchPreset && turn.prompt == value("prompt") &&
               !turn.running && turn.pendingActionId.isEmpty() && turn.references.isEmpty() &&
               turn.cancelled == !value("deny").isEmpty() && !visible<QAbstractButton>("LoomAiAllowTool") &&
               !visible<QAbstractButton>("LoomAiOpenWorkspaceReadArtifact"), "unexpected task status or retained file");
        if (!value("deny").isEmpty()) {
            verify(turn.searchMetadata.isEmpty() && !turn.hasSearchArtifact &&
                   !visible<QAbstractButton>("LoomAiSearchResults"), "denied turn published a result");
            return;
        }
        const auto meta = QJsonDocument::fromJson(turn.searchMetadata.toUtf8()).object();
        verify(meta["directory"] == "north" && meta["query"] == value("query") &&
               meta["truncated"].toBool() == extended && turn.hasSearchArtifact == extended &&
               meta["hits"].toArray().size() == (extended ? 20 : 1), "unexpected projected result");
        if (!extended) return;
        click("LoomAiSearchResults");
        auto* rows = control<QListWidget>("LoomAiWorkspaceSearchResultRows");
        verify(rows->count() == 24 && rows->item(23)->text().contains(value("file")), "missing extended hit");
        rows->setCurrentRow(23);
        const bool regex = value("kind") == "regex";
        if (regex) {
            auto* excerpt = control<QPlainTextEdit>("LoomAiWorkspaceSearchResultExcerpt");
            verify(excerpt->isReadOnly() && excerpt->toPlainText() == value("last"), "wrong local excerpt");
        } else {
            verify(!visible<QPlainTextEdit>("LoomAiWorkspaceSearchResultExcerpt"), "path search exposed content");
        }
        click("LoomAiOpenWorkspaceSearchMatch");
        auto* preview = control<QPlainTextEdit>("loomAiFilePreview");
        wait([&] {
            if (!preview->isReadOnly()) return false;
            if (!regex) return preview->toPlainText().trimmed() == value("last");
            const auto cursor = preview->textCursor();
            return cursor.blockNumber() == 25 && cursor.selectedText() == value("match") &&
                   cursor.selectionStart() - cursor.block().position() == 3;
        }, "Files did not open the exact local path or UTF-16 match");
    }

    QString value(const char* key) const { return fixture.value(QLatin1String(key)).toString(); }
    template<class T> T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* widget : page->findChildren<T*>(QString::fromLatin1(id)))
                if (widget->isVisible()) return widget;
        return nullptr;
    }
    template<class T> T* control(const char* id) const
    {
        T* widget = nullptr;
        wait([&] { widget = visible<T>(id); return widget && widget->isEnabled(); }, id);
        return widget;
    }
    void wait(const std::function<bool()>& ready, const char* message) const
    {
        until([&] {
            if (auto* label = visible<QLabel>("LoomAiError"); label && !label->text().isEmpty())
                throw std::runtime_error(label->text().toStdString());
            if (!state.turns.isEmpty() && !state.turns.first().error.isEmpty())
                throw std::runtime_error(state.turns.first().error.toStdString());
            return ready();
        }, message, 75000);
    }
    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    void send(const QString& text) const
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }
    void command(SessionCommand input)
    {
        settled(sessions.invoke([input](SessionPort& port) { return port.command(input); }));
    }

    InstalledHost& host;
    QDir root;
    QString model, endpoint;
    QJsonObject fixture;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> subscription;
};
}

void exerciseWorkspaceQuery(InstalledHost& host, const QDir& packages, const QDir& profile,
                            const QString& model, unsigned short port, bool reopening)
{
    verify(port && !model.isEmpty(), "invalid loopback model");
    if (!reopening) {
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
    WorkspaceQuery test(host, profile, model, port);
    if (reopening) test.reopen();
    else test.exercise();
    std::cout << (reopening ? "Reopened" : "Exercised") << " workspace query\n" << std::flush;
}
