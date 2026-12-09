#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<class P> void wait(P ready, const char* why)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 5000) { QApplication::processEvents(); QThread::msleep(1); }
    check(ready(), why);
}
template<class T> T* control(QWidget* page, const char* name)
{
    auto* item = page->findChild<T*>(name); check(item, name); return item;
}
class Browser final : public WorkspaceFilesPort {
public:
    QByteArray bytes = QByteArray::fromHex("efbbbf") + QStringLiteral("first\u2029continuation\r\nactual NEEDLE here\r\nlast").toUtf8();
    QByteArray expected;
    pr::CancellationToken token;
    bool hold = false;
    pr::Promise<void> gate;
    int lists = 0, reads = 0;
    QByteArray digest() const { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(); }
    Task identify(QString path, pr::CancellationToken, std::shared_ptr<WorkspaceRoot> out) override
    { *out = {path, path + "-identity"}; return pr::completedTask(); }
    Task list(WorkspaceRoot, QString folder, pr::CancellationToken, std::shared_ptr<WorkspaceListing> out) override
    {
        ++lists;
        out->entries = folder.isEmpty() ? QVector<WorkspaceEntry>{{"notes",true}} : QVector<WorkspaceEntry>{{"text.md",false}};
        return pr::completedTask();
    }
    Task readText(WorkspaceRoot, QString file, QByteArray hash, pr::CancellationToken cancel, std::shared_ptr<WorkspaceText> out) override
    {
        check(file == "notes/text.md", "unexpected read");
        ++reads; expected = hash; token = cancel;
        // This provider ignores the expected digest: the owner must still detect changed bytes.
        *out = {bytes, digest()};
        return hold ? gate.task() : pr::completedTask();
    }
};
class Search final : public WorkspaceSearchPort {
public:
    struct Request {
        WorkspaceRoot root; QString folder, query;
        pr::CancellationToken stop;
        std::shared_ptr<WorkspaceMatches> output;
        pr::Promise<void> done;
    };
    QVector<Request> jobs;
    Task search(WorkspaceRoot root, QString folder, QString query, pr::CancellationToken stop, std::shared_ptr<WorkspaceMatches> output) override
    {
        jobs.append({root, folder, query, stop, output, {}});
        return jobs.last().done.task();
    }
    void finish(int index, const QByteArray& digest, qint64 line = 2)
    {
        auto& job = jobs[index];
        *job.output = {{{"notes/text.md", line, "synthetic display snippet", digest}}, 3, true};
        job.done.resolve();
    }
};

class PatternSearch final : public WorkspaceQueryPort {
public:
    struct Request {
        WorkspaceRoot root;
        QString folder;
        WorkspaceQuerySpec spec;
        pr::CancellationToken stop;
        std::shared_ptr<WorkspaceQueryResult> output;
        pr::Promise<void> done;
    };
    QVector<Request> jobs;
    Task query(WorkspaceRoot root, QString folder, WorkspaceQuerySpec spec, pr::CancellationToken stop,
               std::shared_ptr<WorkspaceQueryResult> output) override
    {
        jobs.append({root, folder, spec, stop, output, {}});
        return jobs.last().done.task();
    }
    void finish(int index, WorkspaceQueryResult result)
    {
        *jobs[index].output = std::move(result);
        jobs[index].done.resolve();
    }
};

void test()
{
    QTemporaryDir directory;
    QString first, second;
    {
        HistoryStore db(directory.path());
        first = db.createWorkspace("A");
        db.changeWorkspaceRoot(db.workspaces().front(), "C:/A", "A-identity");
        second = db.createWorkspace("B");
        db.changeWorkspaceRoot(db.workspaces().last(), "C:/B", "B-identity");
    }
    QSettings(directory.filePath("models.ini"), QSettings::IniFormat).setValue("catalog/workspace", first);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    const auto registry = kernel.services();
    auto browser = std::make_shared<Browser>();
    auto finder = std::make_shared<Search>();
    auto patterns = std::make_shared<PatternSearch>();
    auto basic = registry.stage<WorkspaceFilesPort>({workspaceFilesKey}, browser).value();
    auto optional = registry.stage<WorkspaceSearchPort>({workspaceSearchKey}, finder).value();
    auto advanced = registry.stage<WorkspaceQueryPort>({workspaceQueryKey}, patterns).value();
    check(basic.publish().hasValue() && optional.publish().hasValue() && advanced.publish().hasValue(), "publish services");
    const auto browseRef = registry.find<WorkspaceFilesPort>({workspaceFilesKey}).value();
    const auto searchRef = registry.find<WorkspaceSearchPort>({workspaceSearchKey}).value();
    const auto queryRef = registry.find<WorkspaceQueryPort>({workspaceQueryKey}).value();
    std::atomic_int modelCalls{0};
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest&, const Cancelled&, const TextDelta&) {
        ++modelCalls; return ModelResult{ModelStatus::Completed, {}, "unexpected", {}};
    }, nullptr);
    SessionController session(directory.path(), model);
    session.bindTo({});
    session.files().attach(browseRef, {});
    auto page = session.createPage();
    page->show();
    auto* view = static_cast<loom::ai::ui::WorkbenchView*>(page.get());
    auto* show = control<QPushButton>(view, "loomAiBrowseFiles");
    auto* query = control<QLineEdit>(view, "loomAiFileSearchQuery");
    auto* mode = control<QComboBox>(view, "loomAiFileSearchMode");
    auto* inclusion = control<QLineEdit>(view, "loomAiFileSearchInclude");
    auto* find = control<QPushButton>(view, "loomAiRunFileSearch");
    auto* scope = control<QComboBox>(view, "loomAiFileSearchScope");
    auto* list = control<QListWidget>(view, "loomAiFileSearchHits");
    auto* open = control<QPushButton>(view, "loomAiOpenFileHit");
    auto* tree = control<QTreeWidget>(view, "loomAiFileTree");
    auto* preview = control<QPlainTextEdit>(view, "loomAiFilePreview");
    auto* status = control<QLabel>(view, "loomAiFileStatus");
    auto* stats = control<QLabel>(view, "loomAiFileSearchStatus");
    auto* attach = control<QPushButton>(view, "loomAiAttachWorkspaceFile");
    auto* composerMaterial = control<QLabel>(view, "loomAiMaterial");
    wait([&] { return show->isVisible(); }, "workspace not loaded");
    show->click();
    const auto directoryItem = [&]() -> QTreeWidgetItem* {
        auto* root = tree->topLevelItem(0); return root ? root->child(0) : nullptr;
    };
    wait([&] { return directoryItem(); }, "old provider tree missing");
    auto* folder = directoryItem();
    check(!query->isVisible(), "old provider offered search");
    session.fileSearch().attach(searchRef, {});
    check(query->isVisible() && !mode->isVisible() && !inclusion->isVisible() &&
          directoryItem() == folder && browser->lists == 1, "literal provider changed the old browse UI");
    tree->setCurrentItem(folder);
    const auto search = [&](QString literal) -> int {
        const int index = finder->jobs.size();
        query->setText(literal);
        find->click();
        wait([&] { return finder->jobs.size() > index; }, "search not admitted");
        return index;
    };
    const auto obsolete = search("old");
    const auto rootQuery = search("needle");
    check(finder->jobs[obsolete].stop.isCancellationRequested() && finder->jobs[rootQuery].folder.isEmpty() &&
          finder->jobs[rootQuery].root.identity == "A-identity", "wrong root scope or missing query cancellation");
    finder->finish(rootQuery, browser->digest());
    wait([&] { return list->count() == 1; }, "current results missing");
    finder->finish(obsolete, "wrong");
    QApplication::processEvents();
    check(stats->text().contains("3") && stats->text().contains(QStringLiteral("部分结果可能未显示")) && browser->reads == 0 &&
          !attach->isEnabled(), "search opened file implicitly or hid skipped/limited results");
    scope->setCurrentIndex(1);
    check(!list->count(), "old scope still offered matches");
    const auto sub = search("needle");
    check(finder->jobs[sub].folder == "notes", "selected folder ignored");
    finder->finish(sub, browser->digest());
    wait([&] { return open->isVisible(); }, "match-open action missing");
    open->click();
    wait([&] { return attach->isEnabled(); }, "verified preview unavailable");
    check(browser->expected == browser->digest() && preview->textCursor().selectedText() == "NEEDLE" &&
          !preview->toPlainText().contains("synthetic display snippet") && composerMaterial->isHidden(), "did not locate verified actual text");
    browser->bytes.append(" changed");
    open->click();
    wait([&] { return status->text().contains(QStringLiteral("重新搜索")); }, "stale hit not reported");
    check(!attach->isEnabled() && preview->toPlainText().isEmpty() && composerMaterial->isHidden(), "stale hit became usable material");

    const auto outside = search("needle");
    auto& invalid = finder->jobs[outside];
    *invalid.output = {{{"sibling/text.md", 2, "not selected", browser->digest()}}, 0, false};
    invalid.done.resolve();
    wait([&] { return stats->text().contains(QStringLiteral("范围外")); }, "unscoped result accepted");
    check(!list->count() && !attach->isEnabled() && browser->reads == 2, "out-of-scope hit was offered for read");

    const auto held = search("needle");
    finder->finish(held, browser->digest());
    wait([&] { return open->isVisible(); }, "second result");
    browser->hold = true;
    open->click();
    wait([&] { return browser->reads == 3; }, "checked read did not start");
    session.fileSearch().detach();
    check(browser->token.isCancellationRequested() && !query->isVisible() && directoryItem() == folder, "search retirement retained read or lost tree");
    browser->gate.resolve();
    browser->hold = false;
    QApplication::processEvents();
    check(!attach->isEnabled(), "retired result opened a file");
    folder->setExpanded(true);
    wait([&] { return folder->childCount(); }, "old browse stopped working");
    tree->setCurrentItem(folder->child(0));
    wait([&] { return attach->isEnabled(); }, "old file preview stopped working");
    check(browser->expected.isEmpty(), "ordinary preview inherited search digest");

    session.fileSearch().attach(searchRef, {});
    const auto hidden = search("hide me");
    page->hide();
    check(finder->jobs[hidden].stop.isCancellationRequested(), "page hide kept search active");
    finder->finish(hidden, browser->digest());
    page->show();
    wait([&] { return directoryItem(); }, "reopening lost tree");
    check(list->count() == 0 && query->text().isEmpty(), "hidden result leaked after reshow");
    const auto oldRoot = search("old group");
    view->workspaceRequested(second, false);
    check(finder->jobs[oldRoot].stop.isCancellationRequested(), "group change retained search");
    finder->finish(oldRoot, browser->digest());
    wait([&] { return view->fileBrowser()->root().identity == "B-identity"; }, "second workspace");
    check(!list->count(), "old workspace search survived");
    const auto replaced = search("root replacement");
    view->fileBrowser()->rootRequested("C:/new");
    check(finder->jobs[replaced].stop.isCancellationRequested(), "change-root did not cancel search");
    finder->finish(replaced, browser->digest());
    wait([&] { return view->fileBrowser()->root().path == "C:/new"; }, "new root not saved");
    check(!list->count() && modelCalls == 0 && composerMaterial->isHidden(), "search crossed root or reached model");

    wait([&] { return directoryItem(); }, "new root tree missing");
    tree->setCurrentItem(directoryItem());
    const auto pendingLiteral = search("still literal");
    session.fileSearch().attach(queryRef, {});
    check(mode->isVisible() && mode->currentData() == "literal" && !finder->jobs[pendingLiteral].stop.isCancellationRequested(),
          "query registration interrupted a literal request");
    finder->finish(pendingLiteral, browser->digest());
    wait([&] { return list->count() == 1; }, "literal result lost after adding query service");
    const auto startPattern = [&](QString pattern) {
        const int index = patterns->jobs.size();
        query->setText(pattern);
        find->click();
        wait([&] { return patterns->jobs.size() == index + 1; }, "pattern search not admitted");
        return index;
    };
    mode->setCurrentIndex(mode->findData("glob"));
    scope->setCurrentIndex(1);
    const auto glob = startPattern("**/*.{md,txt}");
    const auto& pathRequest = patterns->jobs[glob];
    check(pathRequest.spec.kind == WorkspaceQueryKind::Glob && pathRequest.spec.pattern == "**/*.{md,txt}" &&
          pathRequest.folder == "notes" && pathRequest.spec.include.isEmpty() && !inclusion->isVisible(), "wrong Glob scope or syntax");
    const auto readsBeforeGlob = browser->reads;
    patterns->finish(glob, {{{"notes/text.md", 123}}, {}, 1, true});
    wait([&] { return list->count() == 1 && open->isEnabled(); }, "Glob results missing");
    check(list->item(0)->text() == "notes/text.md" && stats->text().contains(QStringLiteral("略过 1")) &&
          stats->text().contains(QStringLiteral("部分结果可能未显示")) && browser->reads == readsBeforeGlob,
          "Glob results opened the file implicitly or lost the result coverage");
    open->click();
    wait([&] { return attach->isEnabled(); }, "Glob hit did not open a normal verified-root preview");
    check(browser->expected.isEmpty(), "Glob hit imposed a nonexistent content digest");

    mode->setCurrentIndex(mode->findData("regex"));
    check(inclusion->isVisible() && !attach->isEnabled(), "switch to Regex retained a selected Glob preview");
    browser->bytes = QByteArray::fromHex("efbbbf") + QStringLiteral("first\u2029visual paragraph\r\n🧵审核项\r\nlast").toUtf8();
    inclusion->setText("*.md");
    const auto regex = startPattern(QStringLiteral("审核."));
    check(patterns->jobs[regex].spec.kind == WorkspaceQueryKind::Regex && patterns->jobs[regex].spec.include == "*.md" &&
          patterns->jobs[regex].root.path == "C:/new" && patterns->jobs[regex].folder == "notes", "wrong Regex request");
    patterns->finish(regex, {{}, {{{"notes/text.md", 2, "display only", browser->digest()}, 2, 3}}, 0, false});
    wait([&] { return open->isVisible(); }, "Regex result missing");
    open->click();
    wait([&] { return attach->isEnabled(); }, "Regex preview did not open");
    check(browser->expected == browser->digest() && preview->textCursor().selectedText() == QStringLiteral("审核项"),
          "Regex did not use the verified UTF-16 range");
    browser->bytes.append(" mutated");
    open->click();
    wait([&] { return status->text().contains(QStringLiteral("重新搜索")); }, "stale Regex hit not reported");
    check(!attach->isEnabled() && preview->toPlainText().isEmpty(), "stale Regex bytes available to attach");

    const auto anchored = startPattern("^");
    patterns->finish(anchored, {{}, {{{"notes/text.md", 2, "display only", browser->digest()}, 0, 0}}, 0, false});
    wait([&] { return open->isVisible(); }, "zero-width result missing");
    open->click();
    wait([&] { return attach->isEnabled(); }, "zero-width Regex opened as a literal");
    check(!preview->textCursor().hasSelection() &&
          preview->textCursor().position() == QStringLiteral("first\u2029visual paragraph\n").size(), "zero-width cursor at wrong position");

    const auto escaped = startPattern("^.");
    patterns->finish(escaped, {{}, {{{"notes/../text.md", 2, {}, browser->digest()}, 0, 1}}, 0, false});
    wait([&] { return stats->text().contains(QStringLiteral("范围外")); }, "a noncanonical hit escaped the selected directory");

    const auto retired = startPattern(" ");
    check(patterns->jobs[retired].spec.pattern == " ", "whitespace-only Regex was trimmed");
    session.fileSearch().detachQuery();
    check(patterns->jobs[retired].stop.isCancellationRequested() && !mode->isVisible() && query->isVisible(),
          "query retirement interrupted legacy access or retained Regex");
    patterns->finish(retired, {{}, {{{"notes/text.md", 1, {}, browser->digest()}, 0, 1}}, 0, false});
    QApplication::processEvents();
    check(!list->count(), "late Regex result appeared under literal mode");

    const auto final = search("stop");
    session.fileSearch().attach(queryRef, {});
    mode->setCurrentIndex(mode->findData("regex"));
    const auto finalRegex = startPattern("last$");
    auto closed = session.stop();
    check(finder->jobs[final].stop.isCancellationRequested() && patterns->jobs[finalRegex].stop.isCancellationRequested() &&
          !closed.isReady(), "shutdown did not wait for searches");
    finder->finish(final, browser->digest());
    QApplication::processEvents();
    check(!closed.isReady(), "shutdown did not wait for the pending Regex provider");
    patterns->finish(finalRegex, {});
    wait([&] { return closed.isReady(); }, "shutdown pending");
    check(closed.tryResult()->hasValue(), "shutdown failed");
    HistoryStore db(directory.path());
    check(db.conversations().isEmpty() && modelCalls == 0 && composerMaterial->isHidden(), "manual queries reached the model or history");
}
}
int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try { test(); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
