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
#ifdef LOOM_AI_TEST_SESSION_CATALOG
#include <QFileDialog>
#include <QPointer>
#include <QStandardPaths>
#endif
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
        openInstalledModelSettings();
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

protected:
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

#ifdef LOOM_AI_TEST_SESSION_CATALOG
class OfflineCatalog final : public LocalCatalog {
public:
    using LocalCatalog::LocalCatalog;
    void exercise(const QDir& dir, const QString& phase)
    {
        if (!visible<QListWidget>("LoomAiSessions")) click("LoomAiSessionsToggle");
        list = control<QListWidget>("LoomAiSessions");
        until([&] { return !state.busy && state.sessions.size() == 9; }, "synthetic history did not reopen");
        if (phase == "--session-catalog-arrange") arrange();
        else if (phase == "--session-catalog-export") {
            until([&] { return !entry("A1") && entry("D") && entry("P"); }, "lost collapsed tree preference");
            foldRoot(false);
            verify(entry("E") && entry("E")->data(Qt::UserRole + 3) == "workspace:child", "lost moved conversation");
            expectOrder("A2 A3 A1", true);
            menu("平铺");
            expectOrder("P E D A3 C A1 B A2");
            menu("手动排序");
            verify(list->dragDropMode() == QAbstractItemView::NoDragDrop, "manual reset did not disable dragging");
            expectOrder(recent);
            exportSession(dir, false);
        } else {
            verify(phase == "--session-catalog-reopen", "unknown catalog phase");
            expectOrder(recent);
            verify(list->dragDropMode() == QAbstractItemView::NoDragDrop, "manual reset did not persist");
            exportSession(dir, true);
        }
    }

private:
    QListWidgetItem* entry(const QString& id, int role = Qt::UserRole)
    {
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->data(role) == id) return list->item(i);
        return nullptr;
    }
    void expectOrder(const QString& order, bool rootOnly = false)
    {
        const auto message = ("wrong catalog ordering, expected " + order).toUtf8();
        until([&] {
            QStringList ids;
            for (int i = 0; i < list->count(); ++i) {
                const auto id = list->item(i)->data(Qt::UserRole).toString();
                if (!id.isEmpty() && (!rootOnly || id.startsWith('A'))) ids << id;
            }
            return ids.join(' ') == order;
        }, message.constData(), 2000);
    }
    void activate(const QString& id)
    {
        until([&] { return entry(id) != nullptr; }, "session missing from list");
        list->itemActivated(entry(id));
        until([&] { return state.selectedId == id && state.turns.size() == 1; }, "catalog selected wrong session");
    }
    void foldRoot(bool closed)
    {
        auto* heading = entry("root", Qt::UserRole + 1);
        verify(heading && heading->data(Qt::UserRole + 4).toBool() != closed, "wrong root header");
        list->itemClicked(heading);
        until([&] { return bool(entry("C")) != closed; }, "tree collapse did not affect descendants");
        verify(entry("D") && entry("P"), "prefix peer or pin disappeared with root");
    }
    void row(const QString& id, const QString& action)
    {
        verify(entry(id) && list->itemWidget(entry(id)), "row widget missing");
        auto* more = list->itemWidget(entry(id))->findChild<QAbstractButton*>("LoomAiRowMenu");
        verify(more, "missing row menu");
        more->click();
        for (auto* menu : app.chat()->findChildren<QMenu*>()) {
            if (!menu->isVisible()) continue;
            for (auto* item : menu->findChildren<QAction*>()) {
                if (item->menu() || !item->isEnabled() || (item->objectName() != action && item->text() != action)) continue;
                item->trigger();
                menu->close();
                return;
            }
        }
        throw std::runtime_error("row action not found");
    }
    void arrange()
    {
        menu("平铺");
        expectOrder(recent);
        menu("按工作区");
        verify(entry("C")->data(Qt::UserRole + 2) == 0 && !entry("F"), "bad grouped view");
        menu("按工作区树");
        verify(entry("B")->data(Qt::UserRole + 2) == 1 && entry("C")->data(Qt::UserRole + 2) == 2 &&
               entry("D")->data(Qt::UserRole + 2) == 0, "lexical prefix crossed a workspace boundary");
        foldRoot(true);
        click("LoomAiSearch");
        auto* query = control<QLineEdit>("LoomAiSessionQuery");
        query->setText("Nested catalog");
        expectOrder("C");
        activate("C");
        verify(state.turns.first().answer == "Answer C", "filtered descendant answer mismatch");
        query->clear();
        until([&] { return state.sessions.size() == 9 && !entry("C"); }, "search lost collapsed state");
        foldRoot(false);
        row("E", "Source workspace");
        until([&] { return entry("E") && entry("E")->data(Qt::UserRole + 3) == "workspace:child"; },
              "move did not change workspace");
        menu("查看已归档");
        expectOrder("F");
        activate("F");
        verify(control<QPlainTextEdit>("LoomAiComposer")->isReadOnly(), "archive became writable");
        menu("返回活跃会话");
        menu("平铺");
        menu("手动排序");
        menu("Project root");
        expectOrder("P A3 A2 A1");
        row("A1", "LoomAiMoveUp");
        expectOrder("P A3 A1 A2");
        menu("全部工作区");
        expectOrder("P E D A3 C A1 B A2");
        menu("按工作区");
        expectOrder("A3 A2 A1", true);
        row("A3", "LoomAiMoveDown");
        expectOrder("A2 A3 A1", true);
        menu("按工作区树");
        app.capture("start-session-tree.png");
        foldRoot(true);
    }
    QPointer<QFileDialog> picker(bool pdf = true)
    {
        click(pdf ? "LoomAiExportPdf" : "LoomAiExportMarkdown");
        auto* item = control<QFileDialog>("LoomAiReportPicker");
        verify(item->acceptMode() == QFileDialog::AcceptSave && item->defaultSuffix() == (pdf ? "pdf" : "md"),
               "unexpected export mode or suffix");
        return item;
    }
    static void choose(QPointer<QFileDialog> item, const QString& path)
    {
        verify(item && QMetaObject::invokeMethod(item, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
               "could not simulate file selection");
        if (item && item->isVisible()) item->reject();
    }
    static void late(const QPointer<QFileDialog>& item, const QString& path)
    {
        if (item) { verify(!item->isVisible(), "stale export picker visible"); choose(item, path); }
    }
    void exportSession(const QDir& dir, bool cold)
    {
        activate("A1");
        click("LoomAiReport");
        const auto body = control<QTextBrowser>("LoomAiReportContent")->toPlainText();
        verify(body.contains("项目实测报告") && body.contains("工作记录.txt") && !body.contains("PRIVATE-REFERENCE"),
               "report text or reference mismatch");
        if (cold) { choose(picker(), dir.filePath("reopened.pdf")); return; }
        auto* status = control<QLabel>("LoomAiReportStatus");
        auto old = picker();
        old->reject();
        late(old, dir.filePath("cancelled.pdf"));
        until([&] { return !old; }, "cancelled picker did not expire");
        const auto blocked = dir.filePath("directory.pdf");
        verify(dir.mkdir("directory.pdf"), "cannot set up unwritable target");
        choose(picker(), blocked);
        verify(QFileInfo(blocked).isDir() && status->text().contains("失败"), "save failure not surfaced");
        auto active = picker();
        click("LoomAiExportMarkdown");
        verify(active && active->isVisible() && active->defaultSuffix() == "pdf", "competing format replaced active picker");
        choose(active, dir.filePath("report.pdf"));
        verify(status->text().contains("report.pdf"), "failed export could not be retried");
        choose(picker(false), dir.filePath("report.md"));
        old = picker();
        command({SessionAction::Select, "B"});
        late(old, dir.filePath("changed-owner.pdf"));
        click("LoomAiReport");
        choose(picker(), dir.filePath("other.pdf"));
    }
    QListWidget* list = nullptr;
    const QString recent = "P E D A3 C A2 B A1";
};
#endif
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

#ifdef LOOM_AI_TEST_SESSION_CATALOG
void verifyCatalogTrial(const QString& root)
{
    const auto data = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    verify(QStandardPaths::isTestModeEnabled() && QFileInfo(root).canonicalFilePath() == root &&
           QDir(root).dirName().startsWith("cc-") && QDir::currentPath() == root && data.startsWith(root + "/") &&
           QDir::cleanPath(qEnvironmentVariable("USERPROFILE")) == root, "expected isolated catalog fixture");
}

void exerciseSessionCatalog(InstalledHost& host, const QDir& packages, const QDir& dir, const QString& stage)
{
    const bool init = stage == "--session-catalog-init";
    if (init) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(dir.filePath("history"));
    }
    host.showChat();
    OfflineCatalog catalog(host);
    if (!init) catalog.exercise(dir, stage);
    std::cout << stage.toStdString() << " complete\n" << std::flush;
}
#endif
