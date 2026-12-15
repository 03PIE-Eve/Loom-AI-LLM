#include "../installed_host.hpp"
#include "purge_fixture.hpp"
#include "purge_inputs.hpp"
#include <loom_ai/reminders.hpp>
#include <loom_ai/session.hpp>
#include <loom_ai/workspace_files.hpp>
#include <loom_ai/workflow_session.hpp>
#include <plugin_runtime/loader/qt_store.hpp>
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <iostream>
#include <qt_windows.h>

namespace pr = plugin_runtime;
namespace ai = loom_ai::ports;
namespace purge {
bool owned(const QString& value)
{
    if (trial.isEmpty() || !QDir::isAbsolutePath(value)) return false;
    const auto path = QDir::cleanPath(QDir::fromNativeSeparators(value));
    if (!path.startsWith(trial + '/', Qt::CaseInsensitive)) return false;
    auto current = path;
    for (;;) {
        const auto flags = GetFileAttributesW(QDir::toNativeSeparators(current).toStdWString().c_str());
        if (flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        if (flags == INVALID_FILE_ATTRIBUTES && GetLastError() != ERROR_FILE_NOT_FOUND &&
            GetLastError() != ERROR_PATH_NOT_FOUND) return false;
        const auto parent = QFileInfo(current).absolutePath();
        if (current == parent) break;
        current = parent;
    }
    return true;
}
}


namespace {
using namespace purge;
using Action = pr::ui::ExtensionAction;

// Restrict the installed host to local packages. Automatic extension checks
// use the 30-second timer. Disable that timer even if this process stalls.
class OfflineApp final : public QApplication {
public:
    using QApplication::QApplication;
    bool notify(QObject* object, QEvent* event) override
    {
        if (event->type() == QEvent::Timer) {
            auto* timer = qobject_cast<QTimer*>(object);
            if (timer && timer->interval() >= 30000) { timer->stop(); return true; }
        }
        return QApplication::notify(object, event);
    }
};

const QByteArray document("fixture document that is not application data");
QByteArray read(const QString& path)
{
    verify(owned(path), "read outside the synthetic profile");
    QFile file(path);
    verify(file.open(QIODevice::ReadOnly), "cannot read test file");
    return file.readAll();
}

void write(const QString& path, const QByteArray& data)
{
    verify(owned(path) && QDir().mkpath(QFileInfo(path).absolutePath()), "invalid test file path");
    QFile file(path);
    verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(data) == data.size() && file.flush(),
           "test file already exists or is unwritable");
}

bool hasEntry(const QString& path, const QString& id)
{
    auto source = checked(pr::loader::parseConfiguration(read(path).toStdString()));
    const auto& entries = source.structure().entries();
    const auto key = id.mid(4).toStdString();
    return std::any_of(entries.begin(), entries.end(), [&](const auto& item) {
        return item.second.plugin == key;
    });
}

bool canPurge(InstalledHost& host, const QString& module)
{
    const auto actions = host.installed(module).actions;
    return std::find(actions.begin(), actions.end(), Action::UninstallAndDeleteData) != actions.end();
}

struct Plan {
    const char* module;
    const char* file;
    const char* hash;
};
constexpr Plan packages[] = {
    {files, "loom_ai_tool_files.pluginpkg", PURGE_tool_files},
    {harness, "loom_ai_harness.pluginpkg", PURGE_harness},
    {session, "loom_ai_session.pluginpkg", PURGE_session},
    {ui, "loom_ai_ui.pluginpkg", PURGE_ui},
#if LOOM_AI_TEST_AGENT_PURGE
    {materials, "loom_ai_tool_materials.pluginpkg", PURGE_tool_materials},
    {agent, "loom_ai_agent.pluginpkg", PURGE_agent},
#endif
};

void install(InstalledHost& host, const QString& id)
{
    for (const auto& plan : packages) {
        if (plan.module != id) continue;
        const auto path = QDir(PURGE_ROOT "/packages").absoluteFilePath(plan.file);
        const auto preview = settled(host.previewPackage(path));
        const bool reusesHarness = id == agent && preview.companions.size() == 1 &&
            preview.companions.front().item.id == harness && preview.companions.front().reuse &&
            !preview.companions.front().download && host.installed(harness).packageHash == PURGE_harness;
        verify(preview.item.id == id && preview.sha256 == plan.hash && (preview.companions.empty() || reusesHarness) &&
               !preview.download && preview.item.pluginId == id.mid(4), "package mismatch or unexpected dependency");
        settled(host.installReviewed(preview));
        const auto item = host.installed(id);
        verify(item.packageHash == plan.hash && !item.pending && item.instances == 1 &&
               item.enablement == pr::ui::ExtensionEnablement::Enabled, "package not installed as an active instance");
        return;
    }
    throw std::runtime_error("unapproved package");
}

ai::SessionSnapshot snapshot(InstalledHost& host)
{
    ai::SessionSnapshot current;
    checked(host.service<ai::SessionPort>(ai::sessionKey).withService([&](auto& port) {
        const auto subscription = port.subscribe([&](const auto& state) { current = state; });
        verify(bool(subscription), "cannot subscribe to installed Session");
    }));
    return current;
}

void useSession(InstalledHost& host)
{
    host.showChat();
    auto* page = host.chat();
    auto* editor = page->findChild<QPlainTextEdit*>("LoomAiComposer");
    auto* submit = page->findChild<QPushButton*>("LoomAiSend");
    verify(editor && submit && editor->isEnabled() && !editor->isReadOnly(), "no active editor");
    editor->setPlainText(question);
    verify(submit->isEnabled(), "synthetic submission blocked");
    submit->click();
    until([&] {
        const auto current = snapshot(host);
        return current.sessions.size() == 1 && current.turns.size() == 1 && !current.turns.first().running &&
            current.turns.first().prompt == question && current.turns.first().answer == answer;
    }, "Session did not persist the synthetic turn");
    verify(calls == 1, "model replacement was bypassed");
}

void uiPreferences(InstalledHost& host, bool expected, bool change)
{
    host.showChat();
    auto* page = host.chat();
    auto* history = page->findChild<QPushButton*>("LoomAiHistorySearch");
    verify(history, "missing history search");
    if (!history->isVisible()) {
        auto* sidebar = page->findChild<QAbstractButton*>("LoomAiSessionsToggle");
        verify(sidebar, "missing sidebar");
        sidebar->click();
    }
    until([&] { return history->isVisible() && history->isEnabled(); }, "search disabled");
    history->click();
    auto* dialog = page->findChild<QDialog*>("LoomAiHistorySearchDialog");
    verify(dialog, "missing history dialog");
    auto* index = dialog->findChild<QCheckBox*>("LoomAiIndexedHistorySearch");
    verify(index && index->isChecked() == expected, "UI setting did not match expected retention");
    if (change) index->click();
    dialog->reject();
}

void readDocument(InstalledHost& host, const QString& path)
{
    auto root = std::make_shared<ai::WorkspaceRoot>();
    auto bytes = std::make_shared<ai::WorkspaceText>();
    pr::CancellationSource lifetime;
    const auto fs = host.service<ai::WorkspaceFilesPort>({ai::workspaceFilesKey});
    settled(fs.invoke([&](auto& port) { return port.identify(QFileInfo(path).absolutePath(), lifetime.token(), root); }));
    settled(fs.invoke([&](auto& port) {
        return port.readText(*root, QFileInfo(path).fileName(), {}, lifetime.token(), bytes);
    }));
    verify(!root->identity.isEmpty() && bytes->utf8 == document, "installed Files did not read fixture");
}

void reminder(InstalledHost& host, int expected, bool create = false)
{
    const QString scope(64, 'b');
    checked(host.service<ai::ReminderPort>({ai::reminderKey}).withService([&](auto& service) {
        if (create) checked(service.create({scope, "reminder-1", "test", "fixture title", "fixture body",
                                           QDateTime::currentMSecsSinceEpoch() + 86400000, 0}));
        const auto rows = checked(service.list(scope));
        verify(rows.size() == expected && (!expected || rows.first().definition.prompt == "fixture body"),
               "Harness reminder retention mismatch");
    }));
}



#if LOOM_AI_TEST_AGENT_PURGE
void runAgent(InstalledHost& host, const QString& mode)
{
    const bool workflow = mode == "workflow";
    const auto port = host.service<ai::SessionPort>(ai::sessionKey);
    settled(port.invoke([](auto& session) { return session.command({ai::SessionAction::Select, {}}); }));
    until([&] {
        const auto state = snapshot(host);
        if (!state.agentAvailable || state.busy || !state.selectedId.isEmpty()) return false;
        if (workflow) return host.published<ai::WorkflowSessionPort>(ai::workflowSessionKey);
        if (mode == "user-question") return state.questionAvailable;
        return std::any_of(state.presets.begin(), state.presets.end(), [&](const auto& item) { return item.id == mode; });
    }, "Agent preset was not available");
    agentScenario = mode;
    const auto previous = snapshot(host);
    const auto count = agentCalls;
    ai::SubmitIntent input;
    input.agent = true;
    input.text = "Review the synthetic message.";
    input.submissionId = "purge-" + mode;
    input.workspaceId = previous.selectedWorkspaceId;
    input.route = {"fixture", loopbackEndpoint(), false, false, 1};
    std::cout << "Running installed Agent " << qPrintable(mode) << ".\n" << std::flush;
    if (workflow) {
        settled(host.service<ai::WorkflowSessionPort>({ai::workflowSessionKey}).invoke([&](auto& templates) {
            return templates.start(input, "requirements-coverage/v1",
                                   {{"requirements", "Allow login."}, {"proposal", "Login page."}});
        }));
    } else {
        input.presetId = mode;
        input.currentOnly = true;
        if (mode == "material-workflow") {
            input.document = ai::SessionDocument{"fixture.txt", "synthetic attachment", input.route.model, input.route.endpoint};
        }
        settled(port.invoke([&](auto& session) { return session.submit(input); }));
    }
    auto current = [&] {
        const auto state = snapshot(host);
        return state.selectedId != previous.selectedId && !state.turns.isEmpty() &&
               (!state.busy || !state.turns.last().pendingActionId.isEmpty());
    };
    until(current, "Agent did not produce a result or an approval");
    const auto pending = snapshot(host).turns.last();
    if (!pending.pendingActionId.isEmpty()) {
        verify(mode == "material-workflow" && pending.pendingActionId == "workflow-read",
               "unexpected requested action");
        settled(port.invoke([&](auto& session) { return session.answer(pending.runId, pending.pendingActionId, true); }));
        until([&] { return !snapshot(host).busy; }, "approved material summary did not settle");
    }
    const auto final = snapshot(host).turns.last();
    if (!final.error.isEmpty()) throw std::runtime_error(final.error.toStdString());
    verify(!final.running && !final.cancelled && !final.answer.isEmpty() && agentCalls > count,
           "Agent did not finish the synthetic task");
    agentScenario.clear();
}

void agentPurge(InstalledHost& host, const QString& active, const QString& offline, const QString& workflows,
                const QString& questions, const QString& database)
{
    const auto personal = QDir(workflows).filePath("keep.txt");
    const auto foreign = QDir(questions).filePath("keep.txt");
    write(personal, document);
    write(foreign, document);
    for (const auto mode : {"material-workflow", "workflow", "delegated-review", "team-text", "user-question"})
        runAgent(host, mode);
    QStringList records{QDir(questions).filePath("question-runs.sqlite3")};
    const auto pair = [&](const QString& root) {
        const auto entries = QDir(root).entryInfoList({"*.json", "*.lock"}, QDir::Files);
        verify(entries.size() == 2 && entries.first().completeBaseName() == entries.last().completeBaseName() &&
               entries.first().completeBaseName().size() == 64 && entries.first().suffix() != entries.last().suffix(),
               "missing Agent checkpoint or lock");
        for (const auto& file : entries) records << file.absoluteFilePath();
    };
    pair(workflows);
    pair(QDir(workflows).filePath("templates/requirements-coverage-v1"));
    QDirIterator receipts(QDir(workflows).filePath("delegations"), {"receipt.json"}, QDir::Files, QDirIterator::Subdirectories);
    while (receipts.hasNext()) records << receipts.next();
    verify(records.size() == 7, "missing delegated or team receipt");
    for (const auto& record : records) verify(owned(record) && QFileInfo(record).size() > 0, "invalid Agent file");
    const auto sessions = snapshot(host).sessions.size();
    verify(hasEntry(active, agent) && hasEntry(offline, agent) && canPurge(host, agent), "Agent removal unavailable");
    host.purgeData(agent);
    verify(!host.hasExtension(agent) && !hasEntry(active, agent) && !hasEntry(offline, agent),
           "Agent workspace instance survived");
    for (const auto& record : records) verify(!QFileInfo::exists(record), "Agent file survived its full uninstall");
    for (const auto* suffix : {"-shm", "-wal", "-journal"})
        verify(!QFileInfo::exists(records.first() + suffix), "Agent left a question database sidecar");
    verify(QFileInfo::exists(database) && snapshot(host).sessions.size() == sessions &&
           read(personal) == document && read(foreign) == document, "Agent purge affected unrelated data");
    install(host, agent);
    verify(!read(active).contains("workflowDir") && !read(active).contains("questionJournalDir"),
           "Agent reinstall recovered old custom directories");
    std::cout << "Agent deleted material and template checkpoints, delegation and team receipts, and user questions.\n"
              << std::flush;
}
#endif

void exercise(const QDir& profile)
{
    const QDir workspace(QDir(trial).filePath("work"));
    const auto active = workspace.filePath("session.yaml");
    const auto offline = profile.filePath("platform-workspace/session.yaml");
    const auto settings = profile.filePath("loom-ai-ui.json");
    const auto registry = profile.filePath("loom-ai-session/history-locations.json");
    const auto custom = QDir(trial).filePath("history");
    const auto prior = QDir(trial).filePath("previous");
    const auto database = QDir(custom).filePath("history.sqlite3");
    const auto source = QDir(custom).filePath("user.txt");
    const auto originalJournal = profile.filePath("loom-ai-harness");
    const auto originalReminders = QDir(originalJournal).filePath("reminders");
    const auto journalRoot = LOOM_AI_TEST_HARNESS_PURGE ? QDir(trial).filePath("receipts") : originalJournal;
    const auto reminders = LOOM_AI_TEST_HARNESS_PURGE ? QDir(trial).filePath("reminders") : originalReminders;
    const auto journal = QDir(reminders).filePath("schedules.json");
    const auto adjacent = QDir(reminders).filePath("keep.txt");
    const auto untouched = profile.filePath("unrelated.json");
    write(offline, QByteArray(pr::loader::emptyWorkspaceYaml));
    write(source, document);
    write(untouched, document);
    const auto runtime = QStringLiteral(PURGE_ROOT "/runtime");
    QLibrary uiLibrary(QDir(runtime).filePath("plugin_runtime_ui.dll"));
    uiLibrary.setLoadHints(QLibrary::PreventUnloadHint);
    verify(uiLibrary.load(), "UI runtime unavailable");
    InstalledHost host(runtime, workspace.absolutePath());
    std::cout << "Isolated installed workbench is ready.\n" << std::flush;
    for (const auto& package : packages) {
        install(host, package.module);
        std::cout << "Installed " << package.module << ' ' << qPrintable(host.installed(package.module).version)
                  << ", supports data removal=" << canPurge(host, package.module) << '\n' << std::flush;
    }
    verify(canPurge(host, session) && canPurge(host, ui) && !canPurge(host, files) &&
           canPurge(host, harness) == bool(LOOM_AI_TEST_HARNESS_PURGE),
           "unexpected installed data-removal capabilities");
    if (LOOM_AI_TEST_HARNESS_PURGE) {
        reminder(host, 1, true);
        host.configureEntry("loom.ai.harness", {{"journalDir", journalRoot}, {"reminderDir", reminders}});
        reminder(host, 0);
        verify(read(QDir(originalReminders).filePath("schedules.json")).contains("fixture body"),
               "changing reminder directory altered the original store");
    }
    host.configureHistory(prior);
    host.configureHistory(custom);
#if LOOM_AI_TEST_AGENT_PURGE
    const auto workflows = QDir(trial).filePath("flows");
    const auto questions = QDir(trial).filePath("questions");
    host.configureEntry("loom.ai.agent", {{"workflowDir", workflows}, {"questionJournalDir", questions}});
#endif
    verify(QFileInfo(QDir(prior).filePath("history.sqlite3")).size() > 0, "previous history fixture missing");
    QDirIterator original(profile.filePath("loom-ai-session"), {"history.sqlite3"}, QDir::Files, QDirIterator::Subdirectories);
    verify(original.hasNext(), "default history fixture missing");
    useSession(host);
    uiPreferences(host, false, true);
    readDocument(host, source);
    reminder(host, 1, true);
    write(adjacent, document);
    verify(QFileInfo(database).size() > 0 && read(registry).contains("history") &&
           read(settings).contains("\"indexedHistorySearch\":true") && read(journal).contains("fixture body"),
           "missing fixture before deletion test");
    for (const auto& plugin : packages)
        verify(hasEntry(active, plugin.module), "missing active workspace instance");
    // The real extension manager registered the default workspace during bind.
    // Only the fixture YAML is mirrored, never a user's configured workspace.
    {
        QFile copy(offline);
        const auto yaml = read(active);
        verify(owned(offline) && copy.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
               copy.write(yaml) == yaml.size(), "cannot seed the offline workspace");
    }
    std::cout << "Synthetic chat, UI preferences, document and reminder verified.\n" << std::flush;
    const auto before = read(settings);
    verify(host.rejectsPurge(ui, QString(64, '0')) && hasEntry(active, ui) && hasEntry(offline, ui) &&
           read(settings) == before, "a stale uninstall action changed the fixture");
    host.remove(ui, false);
    verify(hasEntry(active, ui) && hasEntry(offline, ui) && read(settings) == before,
           "ordinary uninstall lost UI data");
    install(host, ui);
    uiPreferences(host, true, false);
    host.setEnabled(ui, false);
    verify(!host.chat() && canPurge(host, ui), "disabled UI cannot be removed completely");
    // A failed hook must restore both the in-memory workspace and the registered offline file.
    {
        const auto lock = CreateFileW(QDir::toNativeSeparators(settings).toStdWString().c_str(),
                                     GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        verify(lock != INVALID_HANDLE_VALUE, "could not reserve the synthetic UI file");
        const auto refused = host.rejectsPurge(ui, host.installed(ui).packageHash);
        CloseHandle(lock);
        verify(refused && hasEntry(active, ui) && hasEntry(offline, ui) && read(settings) == before &&
               host.installed(ui).instances == 1 && host.installed(ui).enablement == pr::ui::ExtensionEnablement::Disabled,
               "failed uninstall did not roll back the disabled instance and UI settings");
        std::cout << "A locked UI file prevented removal and both workspace configurations were restored.\n" << std::flush;
    }
    host.purgeData(ui);
    verify(!host.hasExtension(ui) && !hasEntry(active, ui) && !hasEntry(offline, ui) &&
           !QFileInfo::exists(settings) && snapshot(host).sessions.size() == 1 && QFileInfo::exists(database),
           "UI purge was incomplete or affected Session");
    install(host, ui);
    uiPreferences(host, false, false);
    std::cout << "UI retained preferences on ordinary uninstall and reset after full uninstall.\n" << std::flush;
    host.remove(files, true);
    verify(!host.hasExtension(files) && !hasEntry(active, files) && hasEntry(offline, files) &&
           !host.published<ai::WorkspaceFilesPort>(ai::workspaceFilesKey) && read(source) == document,
           "Files workspace-only removal crossed its boundary");
    install(host, files);
    readDocument(host, source);
    std::cout << "Files removed its current workspace instance and preserved source text.\n" << std::flush;
#if LOOM_AI_TEST_AGENT_PURGE
    agentPurge(host, active, offline, workflows, questions, database);
#endif
    host.purgeData(session);
    verify(!host.hasExtension(session) && !hasEntry(active, session) && !hasEntry(offline, session) &&
           !QFileInfo::exists(database) && !QFileInfo::exists(QDir(prior).filePath("history.sqlite3")) &&
           !QFileInfo::exists(registry) && read(source) == document,
           "Session full uninstall left history or removed the document");
    for (const auto* suffix : {"-wal", "-shm", "-journal"})
        verify(!QFileInfo::exists(database + suffix), "SQLite sidecar survived complete uninstall");
    QDirIterator residual(profile.filePath("loom-ai-session"), {"history.sqlite3*", "history-location.ini"},
                          QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    verify(!residual.hasNext() && !QFileInfo::exists(profile.filePath("loom-ai-session.json")),
           "default history or profile selector survived full uninstall");
    verify(hasEntry(active, ui) && hasEntry(active, files) && hasEntry(offline, harness) &&
           hasEntry(active, harness) && read(journal).contains("fixture body"),
           "Session uninstall removed another plugin's data");
    install(host, session);
    verify(snapshot(host).sessions.isEmpty() && snapshot(host).turns.isEmpty() &&
           !read(active).contains("historyDir"), "Session reinstall recovered deleted data");
    host.showChat();
    std::cout << "Session removed managed and configured histories and returned with fresh defaults.\n" << std::flush;
    reminder(host, 1);
    host.setEnabled(session, false);
    const auto originalFile = QDir(custom).filePath("fixture.txt");
    const QByteArray payload = QByteArray(6100, 'x') + "original-only";
    write(originalFile, payload);
    const auto retained = host.createHarnessCopy(originalFile, payload, journalRoot);
    verify(retained.size() == 2 && read(retained[0]).contains("completed") && !read(retained[1]).isEmpty(),
           "local copy and action receipt were not created");
    std::cout << "Harness approved and retained a real synthetic file and action receipt.\n" << std::flush;
    if (LOOM_AI_TEST_HARNESS_PURGE) host.purgeData(harness);
    else host.remove(harness, true);
    verify(!host.hasExtension(harness) && !hasEntry(active, harness) &&
           hasEntry(offline, harness) != bool(LOOM_AI_TEST_HARNESS_PURGE) &&
           QFileInfo::exists(journal) != bool(LOOM_AI_TEST_HARNESS_PURGE) && read(adjacent) == document,
           "Harness uninstall did not respect the selected scope");
    if (LOOM_AI_TEST_HARNESS_PURGE) {
        for (const auto& dir : {originalJournal, journalRoot, originalReminders, reminders}) {
            QDirIterator stale(dir, {"*.json", "store.version", "writer.lock"},
                               QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
            verify(!stale.hasNext(), "Harness metadata survived full uninstall");
        }
    }
    install(host, harness);
    verify(!read(active).contains("journalDir") && !read(active).contains("reminderDir"),
           "Harness reinstall recovered its old directory settings");
    reminder(host, LOOM_AI_TEST_HARNESS_PURGE ? 0 : 1);
    for (const auto& copy : retained)
        verify(QFileInfo::exists(copy) != bool(LOOM_AI_TEST_HARNESS_PURGE), "unexpected local artifact or receipt after removal");
    verify(read(originalFile) == payload, "Harness touched the source document");
    std::cout << (LOOM_AI_TEST_HARNESS_PURGE ? "Harness purged data.\n" :
        "Harness does not offer data deletion. Removing the instance retained reminders as expected.\n") << std::flush;
    verify(calls == 1 && read(untouched) == document && read(source) == document &&
           read(adjacent) == document, "unexpected data access");
    host.close();
}

int runChild(int argc, char** argv)
{
    trial = QDir::cleanPath(qEnvironmentVariable("LOOM_PURGE_TRIAL"));
    const auto base = QDir(PURGE_TRIALS).absolutePath();
    verify(QFileInfo(trial).absolutePath() == base && QFileInfo(trial).fileName().startsWith("run-") &&
           QFileInfo(trial).canonicalFilePath() == trial && owned(trial + "/temp") &&
           QDir(trial).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot) &&
           QDir::cleanPath(qEnvironmentVariable("USERPROFILE")) == trial, "non-isolated test launch refused");
    QStandardPaths::setTestModeEnabled(true);
    OfflineApp app(argc, argv);
    app.setOrganizationName("Audit");
    app.setApplicationName("Purge");
    app.setQuitOnLastWindowClosed(false);
    const QDir profile(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    verify(owned(profile.absolutePath()) && profile.absolutePath().endsWith("/qttest/Audit/Purge") &&
           !profile.exists() && QStandardPaths::isTestModeEnabled(), "non-isolated Qt profile");
    verify(QDir(PURGE_ROOT "/packages").entryList({"*.pluginpkg"}, QDir::Files).size() == std::size(packages),
           "unexpected test packages");
    exercise(profile);
    return 0;
}

int runParent(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir isolated(PURGE_TRIALS "/run-XXXXXX");
    verify(isolated.isValid(), "failed to create a private test home");
    QProcessEnvironment environment;
    for (const auto& name : {"PATH", "SystemRoot", "WINDIR", "SystemDrive", "COMSPEC"})
        environment.insert(name, qEnvironmentVariable(name));
    for (const auto& name : {"LOOM_PURGE_TRIAL", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"})
        environment.insert(name, isolated.path());
    environment.insert("QT_QPA_PLATFORM", "offscreen");
    QProcess process;
    process.setWorkingDirectory(isolated.path());
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.start(QCoreApplication::applicationFilePath(), QStringList{"--fixture"});
    verify(process.waitForStarted(), "could not launch isolated host");
    if (!process.waitForFinished(24000)) {
        process.kill();
        process.waitForFinished();
        throw std::runtime_error("isolated host timed out");
    }
    verify(isolated.remove(), "private profile cleanup failed");
    verify(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, "purge child failed");
    std::cout << "The parent removed the temporary profile after DLL release.\n";
    return 0;
}
}

int main(int argc, char** argv)
{
    try {
        if (argc == 1) return runParent(argc, argv);
        verify(argc == 2 && QByteArray(argv[1]) == "--fixture", "no external profile arguments allowed");
        return runChild(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "Installed purge failure: " << e.what() << '\n';
        return 1;
    }
}
