#include "local_catalog_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/history_search_session.hpp>
#include <loom_ai/model_catalog.hpp>
#include <loom_ai/session.hpp>
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTextBrowser>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class LocalCatalog {
public:
    explicit LocalCatalog(InstalledHost& host)
        : app(host), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& port) {
            observer = port.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        until([&] { return observer && app.published<ModelCatalogPort>(modelCatalogKey) &&
                            app.published<HistorySearchSessionPort>(historySearchSessionKey); },
              "missing installed catalog or history search service");
    }

    void prepare(const QString& model, unsigned short port)
    {
        click("LoomAiModel");
        const auto endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(port);
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        auto* name = control<QLineEdit>("LoomAiModelId");
        auto* key = control<QLineEdit>("LoomAiCredential");
        auto* choices = control<QComboBox>("LoomAiModelChoices");
        name->clear();
        key->setText("synthetic-loom-test");
        auto refresh = [&] {
            click("LoomAiDiscover");
            until([&] { return choices->count() == 2 && choices->itemText(0) == model &&
                               choices->itemText(1) == "alternate"; }, "catalog query or deduplication failed");
            verify(name->text().isEmpty() && choices->currentIndex() == -1, "refresh selected a model");
        };
        refresh();
        key->clear();
        verify(choices->count() == 0, "old catalog stayed visible after a credential edit");
        refresh();
        choices->setCurrentIndex(0);
        verify(name->text() == model && key->text().isEmpty(), "unexpected saved credential or model");
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model was not saved");
        checked(app.service<ModelSettingsPort>({modelSettingsKey}).withService([&](ModelSettingsPort& settings) {
            const auto route = settings.current();
            verify(!route.hasCredential && route.endpoint == endpoint && route.model == model, "refresh persisted a key");
        }));
        command({SessionAction::CreateWorkspace, {}, "North"});
        ask("BeaconAlpha 航标一。仅回复数字 21。", 1);
        ask("BeaconBeta 航标二。仅回复数字 22。", 2);
        const auto second = state.turns.last().runId;
        command({SessionAction::CreateWorkspace, {}, "South"});
        ask("BeaconGamma 航标三。仅回复数字 23。", 1);
        const auto archived = state.selectedId;
        command({SessionAction::Archive, archived, {}});
        openSearch();
        auto* indexed = control<QCheckBox>("LoomAiIndexedHistorySearch");
        verify(!indexed->isChecked(), "the first search enabled indexing without consent");
        indexed->setChecked(true);
        auto* hits = search("Beacon", 2);
        int at = -1;
        for (int i = 0; i < hits->count(); ++i) {
            auto* item = hits->item(i);
            verify(item->data(Qt::UserRole).toString() != archived, "archived hit in active search");
            if (item->data(Qt::UserRole + 1).toString() == second && !item->data(Qt::UserRole + 2).toBool()) at = i;
        }
        verify(at >= 0, "missing second prompt");
        select(hits, at, "BeaconBeta", "Beacon");
        verify(state.turns.size() == 2 && state.turns.last().runId == second, "wrong conversation opened");
        app.capture("start-search-hit.png");
        std::cout << "Catalog refresh was explicit. Indexed search selected the second prompt.\n" << std::flush;
    }

    void reopen()
    {
        openSearch();
        verify(control<QCheckBox>("LoomAiIndexedHistorySearch")->isChecked(), "lost history indexing preference");
        search("航标", 2);
        verify(control<QLabel>("LoomAiHistorySearchStatus")->text().contains("字面匹配"), "missing short-query fallback");
        control<QDialog>("LoomAiHistorySearchDialog")->reject();
        menu("South");
        menu("查看已归档");
        openSearch();
        auto* hits = search("Beacon", 1);
        verify(hits->item(0)->text().contains("BeaconGamma"), "archive/workspace filters ignored");
        control<QCheckBox>("LoomAiIndexedHistorySearch")->setChecked(false);
        hits = search("BeaconGamma", 1);
        select(hits, 0, "BeaconGamma", "BeaconGamma");
        until([&] {
            auto* input = visible<QPlainTextEdit>("LoomAiComposer");
            return input && input->isReadOnly();
        }, "archived conversation became writable");
        verify(state.turns.size() == 1 && !state.busy, "archive search started a new run");
        std::cout << "Reopened the index preference, checked literal fallback and read-only archived hits.\n" << std::flush;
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
    void command(SessionCommand cmd)
    {
        settled(sessions.invoke([cmd](SessionPort& service) { return service.command(cmd); }));
    }
    void ask(const QString& prompt, int count)
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(prompt);
        click("LoomAiSend");
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            if (state.busy || state.turns.size() != count) return false;
            if (!state.turns.back().error.isEmpty()) throw std::runtime_error(state.turns.back().error.toStdString());
            return !state.turns.back().answer.trimmed().isEmpty();
        }, "missing test turn", 75000);
    }
    void menu(const QString& label)
    {
        click("LoomAiSessionMenu");
        QMenu* menu = nullptr;
        until([&] {
            for (auto* candidate : app.chat()->findChildren<QMenu*>())
                if (candidate->isVisible() && candidate->findChild<QAction*>("LoomAiFlat")) menu = candidate;
            return menu != nullptr;
        }, "history menu did not open");
        for (auto* action : menu->findChildren<QAction*>()) {
            if (action->text() != label || action->menu()) continue;
            action->trigger();
            menu->close();
            return;
        }
        throw std::runtime_error("history menu action unavailable");
    }
    void openSearch()
    {
        if (!visible<QAbstractButton>("LoomAiHistorySearch")) click("LoomAiSessionsToggle");
        click("LoomAiHistorySearch");
        control<QLineEdit>("LoomAiHistoryQuery");
    }
    QListWidget* search(const QString& query, int expected)
    {
        control<QLineEdit>("LoomAiHistoryQuery")->setText(query);
        auto* hits = control<QListWidget>("LoomAiHistoryHits");
        until([&] { return hits->count() == expected && hits->isEnabled(); }, "wrong history result count");
        return hits;
    }
    void select(QListWidget* hits, int index, const QString& text, const QString& selection)
    {
        hits->itemActivated(hits->item(index));
        until([&] {
            if (visible<QDialog>("LoomAiHistorySearchDialog")) return false;
            for (auto* prompt : app.chat()->findChildren<QTextBrowser*>("LoomAiPrompt"))
                if (prompt->isVisible() && prompt->toPlainText().contains(text) &&
                    prompt->textCursor().selectedText() == selection) return true;
            return false;
        }, "history activation did not select the requested prompt");
    }

    InstalledHost& app;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> observer;
};
}

void exerciseLocalCatalog(InstalledHost& host, const QDir& packages, const QDir& workspace,
                          const QString& model, unsigned short port, bool reopen)
{
    verify(port && !model.isEmpty(), "missing catalog audit input");
    if (!reopen) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
    }
    host.showChat();
    LocalCatalog test(host);
    if (reopen) test.reopen();
    else test.prepare(model, port);
}
