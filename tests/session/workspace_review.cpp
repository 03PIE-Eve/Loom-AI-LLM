#include "session_controller.hpp"
#include <plugin_runtime/kernel.hpp>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>
#include <stdexcept>

using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;
namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class F> void wait(F ready, const char* why)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 6000) { QApplication::processEvents(); QThread::msleep(1); }
    check(ready(), why);
}
template<class T> T* widget(QWidget* page, const char* name)
{
    auto* w = page->findChild<T*>(name); check(w, name); return w;
}
const QString secret = "PRIVATE-FILE-ONLY";
class Files final : public WorkspaceReviewPort {
public:
    int captures = 0, compares = 0, holdAt = 0;
    bool hold = false, malformed = false;
    pr::Promise<void> gate;
    pr::CancellationToken token;
    Task capture(WorkspaceRoot root, QString dir, pr::CancellationToken stop, std::shared_ptr<WorkspaceReviewSnapshot> out) override
    {
        check(dir.isEmpty() && root.identity == "root-id" && root.path == "C:/chosen", "capture escaped selected root");
        ++captures;
        out->root = root;
        out->files.append({"notes.txt", secret.toUtf8(), QByteArray(64,'a')});
        out->incomplete = true;
        token = stop;
        return hold || captures == holdAt ? gate.task() : pr::completedTask();
    }
    Task compare(WorkspaceReviewSnapshot before, WorkspaceReviewSnapshot after, pr::CancellationToken, std::shared_ptr<WorkspaceReviewReport> out) override
    {
        check(before.root.identity == after.root.identity && !before.files.isEmpty() && !after.files.isEmpty(), "missing snapshots");
        ++compares;
        out->changes.append({malformed ? "../escape" : "notes.txt", WorkspaceReviewKind::Modified, 1, 1,
            {{secret + "-before", 1, 0}, {secret + "-after", 0, 1}}, false});
        return pr::completedTask();
    }
};
class Agent final : public AgentPort {
public:
    int calls = 0;
    Task start(RunInput input, Delta, Update publish, std::shared_ptr<AgentReply> out) override
    {
        ++calls;
        check(input.snapshots.isEmpty() && input.materialIds.isEmpty() && !input.prompt.contains(secret), "review reached agent");
        publish({"agent-spoof","workspace_review","pretend source"});
        out->text = "agent answer";
        return pr::completedTask();
    }
    bool answer(const QString&, const QString&, bool) override { return false; }
};
void close(SessionController& session)
{
    auto done = session.stop(); wait([&] { return done.isReady(); }, "session did not drain");
    check(done.tryResult()->hasValue(), "retirement failed");
}
void run()
{
    QTemporaryDir history;
    QString group, conversation;
    {
        HistoryStore db(history.path());
        group = db.createWorkspace("project");
        db.changeWorkspaceRoot(db.workspaces().first(), "C:/chosen", "root-id");
        conversation = db.createConversation("review",group);
    }
    QSettings(history.filePath("models.ini"), QSettings::IniFormat).setValue("catalog/workspace", group);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    auto registry = kernel.services();
    auto files = std::make_shared<Files>();
    auto agent = std::make_shared<Agent>();
    auto fb = registry.stage<WorkspaceReviewPort>({workspaceReviewKey},files).value();
    auto ab = registry.stage<AgentPort>({agentKey},agent).value();
    check(fb.publish().hasValue() && ab.publish().hasValue(),"provider publish");
    auto ref = registry.find<WorkspaceReviewPort>({workspaceReviewKey}).value();
    auto aref = registry.find<AgentPort>({agentKey}).value();
    std::atomic_int sends{0};
    auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& req, const Cancelled&,const TextDelta&) {
        check(req.materials.isEmpty() && req.materialIds.isEmpty(), "review became model material");
        for (const auto& msg : req.messages)
            check(!msg.content.contains(secret) && !msg.content.contains("notes.txt"), "review text entered model history");
        ++sends;
        return ModelResult{ModelStatus::Completed, {}, "direct answer", {}};
    },nullptr);
    {
        SessionController session(history.path(), model);
        session.bindTo({});
        auto page = session.createPage();
        page->show();
        auto* prompt = widget<QPlainTextEdit>(page.get(), "loomAiPrompt");
        auto* send = widget<QPushButton>(page.get(), "loomAiSend");
        auto* checkBox = widget<QCheckBox>(page.get(), "loomAiReviewThisTurn");
        auto buttons = [&] { return page->findChildren<QPushButton*>("loomAiOpenWorkspaceReview"); };
        auto answers = [&] { return page->findChildren<QPushButton*>("loomAiReport").size(); };
        auto submit = [&](const QString& text) {
            prompt->setPlainText(text);
            wait([&] { return send->isEnabled(); }, "send not ready");
            send->click();
        };
        wait([&] { return widget<QTreeWidget>(page.get(),"loomAiSessions")->currentItem() != nullptr; }, "existing conversation not restored");
        submit("ordinary");
        wait([&] { return answers() == 1; }, "without Files lost normal Q&A");
        check(!checkBox->isVisible() && buttons().isEmpty(), "unrequested review surfaced");
        session.fileReview().attach(ref, {});
        wait([&] { return checkBox->isVisible(); }, "review option missing");
        check(!checkBox->isChecked() && files->captures == 0, "review enabled by browsing");
        checkBox->click();
        files->hold = true;
        submit("record this turn");
        wait([&] { return files->captures == 1; }, "did not capture before sending");
        check(sends == 1, "model called before baseline capture");
        files->hold = false;
        files->gate.resolve();
        wait([&] { return buttons().size() == 1; }, "review missing from terminal answer");
        check(sends == 2 && files->captures == 2 && files->compares == 1 && !checkBox->isChecked(), "wrong review lifecycle");
        buttons().first()->click();
        auto* rows = widget<QListWidget>(page.get(),"loomAiWorkspaceReviewFiles");
        auto* preview = widget<QPlainTextEdit>(page.get(),"loomAiWorkspaceReviewDiff");
        auto* info = widget<QLabel>(page.get(),"loomAiWorkspaceReviewStatus");
        check(rows->count() == 1 && rows->item(0)->data(Qt::UserRole).toString() == "notes.txt" &&
              info->text().contains(QStringLiteral("部分")) && preview->isReadOnly() &&
              preview->toPlainText().contains(secret + "-before") && preview->toPlainText().contains(secret + "-after"),
              "local partial diff unavailable");
        widget<QPushButton>(page.get(),"loomAiCloseWorkspaceReview")->click();
        submit("another ordinary");
        wait([&] { return answers() == 3; }, "follow-up did not settle");
        check(files->captures == 2 && buttons().size() == 1, "review leaked into next turn");
        session.attachAgent(aref, {});
        auto* mode = widget<QComboBox>(page.get(),"loomAiMode");
        mode->setCurrentIndex(mode->findData(true));
        checkBox->click();
        files->malformed = true;
        submit("agent case");
        wait([&] { return buttons().size() == 2; }, "agent result missing");
        buttons().last()->click();
        check(rows->count() == 0 && info->text().contains(QStringLiteral("无法判断")) && agent->calls == 1,
              "unsafe file result persisted or lost agent answer");
        widget<QPushButton>(page.get(),"loomAiCloseWorkspaceReview")->click();
        mode->setCurrentIndex(mode->findData(false));
        checkBox->click();
        files->gate = pr::Promise<void>{};
        files->hold = true;
        submit("detach before capture finishes");
        wait([&] { return files->captures == 5; }, "missing interrupted capture");
        session.fileReview().detach();
        check(files->token.isCancellationRequested(), "service retirement did not cancel file IO");
        files->gate.resolve();
        wait([&] { return buttons().size() == 3; }, "retirement lost admitted answer");
        check(!checkBox->isVisible() && sends == 4 && files->compares == 2, "old callback captured new state");
        session.fileReview().attach(ref, {});
        checkBox->click();
        files->gate = pr::Promise<void>{};
        submit("cancel capture");
        wait([&] { return files->captures == 6; }, "capture not held for stop");
        widget<QPushButton>(page.get(),"loomAiStop")->click();
        check(files->token.isCancellationRequested(), "stop did not cancel baseline");
        files->gate.resolve();
        wait([&] { return buttons().size() == 4; }, "cancel lost terminal review status");
        check(sends == 4 && files->compares == 2, "cancelled baseline reached model");
        files->hold = false;
        files->holdAt = 8;
        files->malformed = false;
        files->gate = pr::Promise<void>{};
        checkBox->click();
        submit("withdraw root after model reply");
        wait([&] { return files->captures == 8; }, "final capture not held");
        auto* view = static_cast<loom::ai::ui::WorkbenchView*>(page.get());
        view->fileBrowser()->rootRequested({});
        check(files->token.isCancellationRequested(), "withdrawing root did not cancel terminal read");
        files->gate.resolve();
        wait([&] { return buttons().size() == 5 && !checkBox->isVisible(); }, "root withdrawal did not settle");
        check(sends == 5 && files->compares == 2 && answers() == 6, "stale root result or lost already-finished answer");
        close(session);
    }
    {
        HistoryStore db(history.path());
        const auto turns = db.turns(conversation);
        check(turns.size() == 7, "unexpected turn count");
        int reviewEvents = 0;
        for (const auto& event : db.eventsAfter(conversation, 0)) {
            check(!event.text.contains(secret) && !event.text.contains("C:/chosen") && !event.text.contains("pretend source"),
                  "source, absolute path or spoof in history");
            reviewEvents += event.kind == "workspace_review";
        }
        check(reviewEvents == 5, "review stored for wrong attempts");
    }
    {
        SessionController session(history.path());
        session.bindTo({});
        auto page = session.createPage(); page->show();
        wait([&] { return page->findChildren<QPushButton*>("loomAiOpenWorkspaceReview").size() == 5; }, "cold review missing");
        widget<QPushButton>(page.get(),"loomAiOpenWorkspaceReview")->click();
        check(widget<QListWidget>(page.get(),"loomAiWorkspaceReviewFiles")->count() == 1 &&
              widget<QPlainTextEdit>(page.get(),"loomAiWorkspaceReviewDiff")->toPlainText().contains(QStringLiteral("已释放")),
              "cold review implied snapshots persisted");
        close(session);
    }
    auto done = kernel.close(); wait([&] { return done.isReady(); }, "kernel retirement stalled");
}
}

int main(int argc, char** argv)
{
    QApplication app(argc,argv);
    try { run(); return 0; }
    catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
