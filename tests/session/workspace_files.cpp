#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <cstdio>

using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;
using View = loom::ai::ui::WorkbenchView;

namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class P> void wait(P checkReady, const char* message)
{
    QElapsedTimer timer;
    timer.start();
    while (!checkReady() && timer.elapsed() < 5000) { QApplication::processEvents(); QThread::msleep(1); }
    check(checkReady(), message);
}
template<class T> T* control(QWidget* page, const char* name)
{
    auto* widget = page->findChild<T*>(name);
    check(widget, name);
    return widget;
}
class FakeFiles final : public WorkspaceFilesPort {
public:
    const QString root = "C:/chosen";
    QByteArray bytes = "confirmed local contents\r\n";
    QStringList listed;
    int previews = 0, snapshots = 0;
    int identified = 0;
    bool holdIdentity = false;
    bool hold = false, corrupt = false;
    pr::Promise<void> gate, identityGate;
    pr::CancellationToken lastToken, lastRootToken;
    Task identify(QString path, pr::CancellationToken token, std::shared_ptr<WorkspaceRoot> out) override
    {
        check(path == root, "wrong root query");
        ++identified;
        lastRootToken = token;
        *out = {path, "volume:file-id"};
        return holdIdentity ? identityGate.task() : pr::completedTask();
    }
    Task list(WorkspaceRoot selected, QString path, pr::CancellationToken, std::shared_ptr<WorkspaceListing> out) override
    {
        check(selected.identity == "volume:file-id", "list missing identity");
        listed.append(path);
        out->entries = path.isEmpty() ? QVector<WorkspaceEntry>{{"notes", true}} : QVector<WorkspaceEntry>{{"test.md", false}};
        return pr::completedTask();
    }
    Task readText(WorkspaceRoot selected, QString path, QByteArray expected, pr::CancellationToken token,
                  std::shared_ptr<WorkspaceText> out) override
    {
        check(selected.path == root && selected.identity == "volume:file-id" && path == "notes/test.md", "read outside selected scope");
        const auto hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        if (expected.isEmpty()) ++previews;
        else {
            ++snapshots;
            if (expected != hash) return pr::failedTask(pr::makeError(pr::ErrorCode::ConfigConflict, "File changed"));
        }
        *out = {corrupt ? QByteArray("different bytes") : bytes, hash};
        lastToken = token;
        return hold && !expected.isEmpty() ? gate.task() : pr::completedTask();
    }
};

class ContributedBrowser final : public WorkspaceBrowserPort {
public:
    class Pane final : public WorkspaceBrowserPanel {
    public:
        explicit Pane(WorkspaceBrowserCallbacks actions) : actions(std::move(actions)) {}
        QWidget& widget() noexcept override { return panel; }
        void setScope(const WorkspaceBrowserScope& next) override { scope = next; }
        void open(const WorkspaceBrowserTarget&, const QString&) override {}
        WorkspaceBrowserCallbacks actions;
        WorkspaceBrowserScope scope;
    private:
        QWidget panel;
    };

    std::unique_ptr<WorkspaceBrowserPanel> create(WorkspaceBrowserCallbacks actions) override
    {
        auto pane = std::make_unique<Pane>(std::move(actions));
        last = pane.get();
        widget = &pane->widget();
        ++created;
        return pane;
    }

    QPointer<QWidget> widget;
    Pane* last = nullptr;
    int created = 0;
};

void run()
{
    QTemporaryDir directory;
    QString id;
    {
        HistoryStore db(directory.path());
        id = db.createWorkspace("known workspace");
    }
    QSettings(directory.filePath("models.ini"), QSettings::IniFormat).setValue("catalog/workspace", id);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    auto registry = kernel.services();
    auto files = std::make_shared<FakeFiles>();
    auto provider = registry.stage<WorkspaceFilesPort>({workspaceFilesKey}, files).value();
    check(provider.publish().hasValue(), "provider publish");
    const auto ref = registry.find<WorkspaceFilesPort>({workspaceFilesKey}).value();
    QVector<ModelRequest> requests;
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        requests.append(request); return ModelResult{ModelStatus::Completed, {}, "accepted", {}};
    }, nullptr);
    SessionController session(directory.path(), model);
    session.bindTo({});
    auto page = session.createPage();
    page->show();
    auto* view = static_cast<View*>(page.get());
    auto* browse = control<QPushButton>(view, "loomAiBrowseFiles");
    auto* tree = control<QTreeWidget>(view, "loomAiFileTree");
    auto* preview = control<QPlainTextEdit>(view, "loomAiFilePreview");
    auto* attach = control<QPushButton>(view, "loomAiAttachWorkspaceFile");
    auto* consent = control<QCheckBox>(view, "loomAiAllowMaterialUpload");
    auto* prompt = control<QPlainTextEdit>(view, "loomAiPrompt");
    auto* send = control<QPushButton>(view, "loomAiSend");
    auto* status = control<QLabel>(view, "loomAiStatus");
    prompt->setPlainText("summarize this file");
    wait([&] { return send->isEnabled(); }, "standalone Q&A unavailable");
    check(browse->isHidden(), "browser appeared without provider or selected root");
    session.files().attach(ref, {});
    wait([&] { return !browse->isHidden(); }, "browse unavailable in named workspace");
    browse->click();
    check(tree->topLevelItemCount() == 0 && files->listed.isEmpty(), "implicit directory access");
    view->fileBrowser()->rootRequested(files->root);
    auto document = [&]() -> QTreeWidgetItem* {
        auto* root = tree->topLevelItem(0);
        auto* sub = root ? root->child(0) : nullptr;
        return sub ? sub->child(0) : nullptr;
    };
    wait([&] { return tree->topLevelItem(0) && tree->topLevelItem(0)->childCount(); }, "root list");
    check(files->listed == QStringList{QString{}} && files->previews == 0, "directory scanned recursively");
    auto selectFile = [&] {
        wait([&] { return tree->topLevelItem(0) && tree->topLevelItem(0)->childCount(); }, "root not restored");
        tree->topLevelItem(0)->child(0)->setExpanded(true);
        wait([&] { return document(); }, "nested directory");
        tree->setCurrentItem(document());
        wait([&] { return attach->isEnabled(); }, "preview not ready");
    };
    selectFile();
    check(preview->toPlainText().contains("confirmed local") && requests.isEmpty() && consent->isHidden(),
          "preview implicitly attached or sent file");
    attach->click();
    check(!send->isEnabled() && !consent->isHidden() && files->snapshots == 0, "missing explicit model permission");
    consent->click();
    const auto original = files->bytes;
    files->bytes.append("changed");
    send->click();
    wait([&] { return files->snapshots == 1 && send->isEnabled(); }, "changed file did not reject admission");
    check(status->text().contains("changed") && requests.isEmpty() && !prompt->toPlainText().isEmpty(), "changed bytes reached model");
    files->bytes = original;
    files->corrupt = true;
    send->click();
    wait([&] { return files->snapshots == 2 && send->isEnabled(); }, "incorrect declared digest accepted");
    check(requests.isEmpty(), "unchecked bytes reached model");
    files->corrupt = false;
    files->hold = true;
    send->click();
    wait([&] { return files->snapshots == 3; }, "held read not started");
    control<QPushButton>(view, "loomAiStop")->click();
    check(files->lastToken.isCancellationRequested(), "stop did not cancel pending file IO");
    files->gate.resolve();
    wait([&] { return send->isEnabled(); }, "cancel did not drain");
    check(requests.isEmpty(), "cancel dispatched a model request");

    files->gate = pr::Promise<void>{};
    send->click();
    wait([&] { return files->snapshots == 4; }, "pending root withdrawal");
    control<QPushButton>(view, "loomAiClearWorkspaceRoot")->click();
    check(files->lastToken.isCancellationRequested(), "root withdrawal retained a live file read");
    files->gate.resolve();
    wait([&] { return !tree->topLevelItemCount() && send->isEnabled(); }, "root withdrawal failed");
    send->click();
    check(requests.isEmpty() && files->snapshots == 4, "cleared root was still readable");
    view->fileBrowser()->rootRequested(files->root);
    selectFile();
    attach->click();
    consent->click();
    files->gate = pr::Promise<void>{};
    send->click();
    wait([&] { return files->snapshots == 5; }, "held read after restoring root");
    session.files().detach();
    check(files->lastToken.isCancellationRequested(), "retired service retained a live reader");
    files->gate.resolve();
    wait([&] { return send->isEnabled(); }, "retired read not drained");
    check(requests.isEmpty() && !browse->isHidden(), "retired service dispatched or hid stored association");
    send->click();
    wait([&] { return status->text().contains(QStringLiteral("不可用")); }, "disconnected send not rejected");
    check(requests.isEmpty() && files->snapshots == 5, "disconnected draft escaped");
    files->hold = false;
    session.files().attach(ref, {});
    selectFile();
    attach->click();
    check(!consent->isChecked(), "new selection inherited prior permission");
    consent->click();
    send->click();
    wait([&] { return view->findChild<QPushButton*>("loomAiReport"); }, "accepted file missing from history");
    check(requests.size() == 1 && requests.front().materials.size() == 1 &&
          requests.front().materials.front().content.toUtf8() == original, "wrong model input");
    auto closed = session.stop();
    wait([&] { return closed.isReady(); }, "retirement");
    check(closed.tryResult()->hasValue(), "retirement failed");
    HistoryStore persisted(directory.path());
    check(persisted.workspaceRootMatches(id, files->root, "volume:file-id"), "lost workspace root");
    const auto chats = persisted.conversations();
    check(chats.size() == 1 && chats.front().workspaceId == id, "wrong chat scope");
    const auto turns = persisted.turns(chats.front().id);
    check(turns.size() == 1 && turns.front().materials.size() == 1, "rejection persisted a partial run");
    const auto material = turns.front().materials.front();
    check(material.content == original && material.name == "notes/test.md" && material.allowModelSend &&
          material.approvedEndpoint == defaultVllmEndpoint().toString(), "snapshot or endpoint permission changed on reopen");
}

void runWithContributedBrowser()
{
    QTemporaryDir directory;
    QString workspace;
    {
        HistoryStore db(directory.path());
        workspace = db.createWorkspace("contributed browser");
    }
    QSettings(directory.filePath("models.ini"), QSettings::IniFormat).setValue("catalog/workspace", workspace);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    auto registry = kernel.services();
    auto files = std::make_shared<FakeFiles>();
    auto browser = std::make_shared<ContributedBrowser>();
    auto filePublication = registry.stage<WorkspaceFilesPort>({workspaceFilesKey}, files).value();
    auto browserPublication = registry.stage<WorkspaceBrowserPort>({workspaceBrowserKey}, browser).value();
    check(filePublication.publish().hasValue() && browserPublication.publish().hasValue(), "file panel test publications");
    QVector<ModelRequest> requests;
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        requests.append(request);
        return ModelResult{ModelStatus::Completed, {}, "accepted", {}};
    }, nullptr);

    SessionController session(directory.path(), model);
    session.bindTo({});
    session.files().attach(registry.find<WorkspaceFilesPort>({workspaceFilesKey}).value(), {});
    pr::CancellationSource browserLife;
    session.fileBrowser().attach(registry.find<WorkspaceBrowserPort>({workspaceBrowserKey}).value(), browserLife.token());
    check(browser->created == 0, "browser provider mounted before a page requested it");
    auto page = session.createPage();
    page->show();
    auto* browse = control<QPushButton>(page.get(), "loomAiBrowseFiles");
    wait([&] { return !browse->isHidden() && browser->last->scope.workspaceId == workspace; },
         "initial workspace did not reach the contributed browser");
    browse->click();
    check(browser->widget && browser->widget->isVisible(), "the contributed browser is not visible");
    files->holdIdentity = true;
    browser->last->actions.rootRequested(browser->last->scope.revision, files->root);
    wait([&] { return files->identified == 1; }, "contributed root verification did not enter Files");
    browser->widget->hide();
    check(files->lastRootToken.isCancellationRequested(), "hiding a contribution left a root lookup in flight");
    files->identityGate.resolve();
    wait([&] { return browser->last->scope.available; }, "cancelling root lookup left the browser disabled");
    check(browser->last->scope.root.identity.isEmpty(), "a cancelled root lookup became the active directory");
    files->holdIdentity = false;
    browse->click();
    browser->last->actions.rootRequested(browser->last->scope.revision, files->root);
    wait([&] { return browser->last->scope.available && browser->last->scope.root.identity == "volume:file-id"; },
         "browser root was not identified and persisted");
    check(files->listed.isEmpty(), "hidden legacy browser read the directory beside the contributed panel");

    auto* prompt = control<QPlainTextEdit>(page.get(), "loomAiPrompt");
    auto* consent = control<QCheckBox>(page.get(), "loomAiAllowMaterialUpload");
    auto* send = control<QPushButton>(page.get(), "loomAiSend");
    prompt->setPlainText("summarize the attachment");
    browser->last->actions.attachmentSelected(browser->last->scope.revision, "notes/test.md",
                                              QCryptographicHash::hash(files->bytes, QCryptographicHash::Sha256).toHex());
    check(!send->isEnabled() && !consent->isHidden() && files->snapshots == 0 && requests.isEmpty(),
          "contributed attachment bypassed the existing consent and snapshot checks");
    consent->click();
    send->click();
    wait([&] { return page->findChild<QPushButton*>("loomAiReport"); }, "contributed attachment was not committed");
    check(files->snapshots == 1 && requests.size() == 1 && requests.front().materials.size() == 1 &&
          requests.front().materials.front().content.toUtf8() == files->bytes, "wrong contributed snapshot");

    page.reset();
    check(browser->widget.isNull(), "closing the page left a supplier widget alive");
    page = session.createPage();
    page->show();
    check(browser->created == 2 && browser->widget, "reopening the page did not bind a fresh panel");
    browserLife.requestCancel();
    session.fileBrowser().detach();
    check(browser->widget.isNull(), "retirement did not destroy the supplier widget synchronously");
    browse = control<QPushButton>(page.get(), "loomAiBrowseFiles");
    wait([&] { return !browse->isHidden(); }, "compatible file service did not return after panel retirement");
    browse->click();
    wait([&] { return !files->listed.isEmpty(); }, "legacy panel could not read through the retained file binding");
    pr::CancellationSource anotherBrowserLife;
    session.fileBrowser().attach(registry.find<WorkspaceBrowserPort>({workspaceBrowserKey}).value(), anotherBrowserLife.token());
    browse->click();
    const auto directoryReads = files->listed.size();
    auto closed = session.stop();
    wait([&] { return closed.isReady(); }, "session with contributed browser did not drain");
    check(closed.tryResult()->hasValue() && browser->widget.isNull() && files->listed.size() == directoryReads,
          "session shutdown failed or restarted legacy directory reads");
}
}
int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try { run(); runWithContributedBrowser(); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
