#include "diagnostics_cases.hpp"
#include <loom_ai/session.hpp>
#include <plugin_runtime/ui/output.hpp>
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <iostream>

namespace {
using namespace loom_ai::ports;
namespace ui = plugin_runtime::ui;
const QString sourceId = "plugin/loom.ai.session";
const QStringList terminal{"completed", "failed", "cancelled"};

bool diagnostic(const ui::OutputEntry& row)
{
    const auto text = QString::fromStdString(row.text);
    verify(!text.contains("PRIVATE-"), "model input or output leaked to the desktop");
    const bool channel = QString::fromStdString(row.channel).section('/', -1) == "ai-diagnostics";
    if (!channel && !text.startsWith("AI run ")) return false;
    verify(channel && row.owner.has_value(), "unscoped run diagnostic");
    return true;
}

QByteArray load(const QString& path)
{
    QFile file(path);
    verify(file.open(QIODevice::ReadOnly), "missing diagnostic evidence");
    return file.readAll();
}

class Diagnostics {
public:
    Diagnostics(InstalledHost& host, const QDir& root, QString model, unsigned short port)
        : host(host), root(root), model(std::move(model)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            observer = service.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        verify(bool(observer), "missing session observer");
    }

    void configure()
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model settings did not close");
    }

    void location(const QString& name, bool cold)
    {
        if (cold) {
            verify(state.sessions.size() == 1, "another workspace history was visible");
            command({SessionAction::Select, state.sessions.first().id, {}});
        } else {
            verify(state.sessions.isEmpty(), "fresh history directory inherited conversations");
            configure();
            control<QPlainTextEdit>("LoomAiComposer")->setPlainText("PRIVATE-STORE-" + name);
            click("LoomAiSend");
        }
        until([&] { return !state.busy && state.turns.size() == 1; }, "no turn in selected history");
        verify(state.sessions.size() == 1 && state.turns.first().answer == "ANSWER-" + name,
               "history crossed workspace or explicit directory boundary");
    }

    void send(bool unavailable)
    {
        configure();
        for (int i = 0; i < (unavailable ? 1 : terminal.size()); ++i) {
            control<QPlainTextEdit>("LoomAiComposer")->setPlainText("PRIVATE-PROMPT-" + terminal[i]);
            click("LoomAiSend");
            if (i == 2) {
                until([&] { return root.exists("cancel-entered"); }, "third request did not reach the fixture");
                click("LoomAiStop");
            }
            until([&] { return !state.busy && state.turns.size() == i + 1 && !state.turns.last().running; },
                  "diagnostic run did not settle");
            const auto& row = state.turns.last();
            verify(i == 0 ? row.answer == "PRIVATE-ANSWER" : i == 1 ? !row.error.isEmpty() : row.cancelled,
                   "unexpected diagnostic result");
        }
        if (unavailable) {
            verify(!host.published<ui::OutputService>("ui.output"), "output port was not isolated");
            inspect(false, {"completed"}, "without-output");
            return;
        }
        const auto original = state.selectedId;
        const auto origin = state.turns.first().runId;
        const auto codes = inspect(false, terminal, "live");
        verifyLive(codes);

        // Switching sessions must revoke an open dialog and its copy callback.
        QPointer<QDialog> previous = control<QDialog>("LoomAiConversationDiagnostics");
        QPointer<QAbstractButton> copy = control<QAbstractButton>("LoomAiCopyDiagnosticRunCode");
        command({SessionAction::Branch, original, origin});
        until([&] { return !previous || !previous->isVisible(); }, "stale diagnostic dialog survived a branch");
        QApplication::clipboard()->setText("sentinel");
        if (copy) copy->click();
        verify(QApplication::clipboard()->text() == "sentinel", "copied a code outside its scope");
        inspect(true, {"completed"}, {});
        verifyLive(codes);
        command({SessionAction::Archive, original, {}});

        const auto archive = host.outputArchive();
        const auto proof = QJsonDocument(QJsonObject{{"session", original}, {"archive", archive->currentRun()},
            {"codes", QJsonArray::fromStringList(codes)}}).toJson();
        QFile file(root.filePath("trace.json"));
        verify(file.open(QIODevice::NewOnly | QIODevice::WriteOnly) && file.write(proof) == proof.size(), "proof not saved");
    }

    void reopen()
    {
        const auto proof = QJsonDocument::fromJson(load(root.filePath("trace.json"))).object();
        const auto id = proof.value("session").toString();
        const auto archiveRun = proof.value("archive").toString();
        command({SessionAction::Select, id, {}});
        const auto codes = inspect(false, terminal, "cold");
        verify(QJsonArray::fromStringList(codes) == proof.value("codes").toArray() &&
               load(root.filePath("live.json")) == load(root.filePath("cold.json")), "cold diagnostics changed");
        verify(rows().isEmpty(), "archived diagnosis replayed into live output");
        const auto archive = host.outputArchive();
        QSet<QString> expected;
        for (int i = 0; i < codes.size(); ++i) {
            expected.insert("AI run " + codes[i] + " started");
            expected.insert("AI run " + codes[i] + " " + terminal[i]);
        }
        const auto warnings = archive->scanDescending(archiveRun, 0, [&](const ui::detail::LogRecord& item) {
            if (!diagnostic(item.entry)) return true;
            verify(item.sourceId == sourceId && item.moduleId == "org.loom.ai.session" &&
                   expected.remove(QString::fromStdString(item.entry.text)), "wrong or repeated archived diagnostic");
            return true;
        });
        verify(warnings.isEmpty() && expected.isEmpty(), "Runtime Logs did not retain all diagnostic lines");
        control<QDialog>("LoomAiConversationDiagnostics")->reject();
        control<QDialog>("LoomAiSessionStatistics")->reject();
        auto* window = host.chat()->window();
        auto* previous = window->findChild<QAction*>("PluginRuntimePreviousOutput");
        verify(previous, "missing previous-output command");
        previous->trigger();
        auto* runs = window->findChild<QComboBox*>("PluginRuntimeOutputRun");
        auto* targets = window->findChild<QComboBox*>("PluginRuntimeOutputTarget");
        auto* search = window->findChild<QLineEdit*>("PluginRuntimeOutputSearch");
        auto* output = window->findChild<QPlainTextEdit*>("WorkbenchHostOutput");
        verify(runs && runs->currentData() == archiveRun && targets && targets->findData(sourceId) >= 0 &&
               search && output, "previous Session output unavailable");
        targets->setCurrentIndex(targets->findData(sourceId));
        for (const auto& code : codes) {
            search->setText(code);
            until([&] { return output->toPlainText().count(code) == 2; }, "copied code did not find both archived lines");
        }
    }

private:
    QList<ui::OutputEntry> rows() const
    {
        QList<ui::OutputEntry> found;
        for (const auto& row : host.outputEntries()) if (diagnostic(row)) found.append(row);
        return found;
    }
    void verifyLive(const QStringList& codes) const
    {
        QList<ui::OutputEntry> log;
        until([&] { log = rows(); return log.size() >= 2 * codes.size(); }, "missing diagnostic output");
        verify(log.size() == 2 * codes.size(), "duplicate diagnostic lines");
        for (int i = 0; i < codes.size(); ++i) {
            const auto& first = log[2 * i];
            const auto& last = log[2 * i + 1];
            const auto prefix = "AI run " + codes[i] + " ";
            verify(QString::fromStdString(first.text) == prefix + "started" &&
                   QString::fromStdString(last.text) == prefix + terminal[i] && first.sequence < last.sequence &&
                   first.owner->instance == last.owner->instance && first.owner->epoch == last.owner->epoch &&
                   host.outputOwnerModule(*first.owner) == "org.loom.ai.session", "unexpected diagnostic message or owner");
        }
    }
    QStringList inspect(bool inherited, const QStringList& statuses, const QString& name)
    {
        click("LoomAiMore");
        auto* menu = control<QMenu>("LoomAiActions");
        auto* action = menu->findChild<QAction*>("LoomAiStatistics");
        verify(action && action->isEnabled(), "statistics action missing");
        action->trigger();
        menu->close();
        click("LoomAiOpenDiagnostics");
        auto* chooser = control<QComboBox>("LoomAiDiagnosticRun");
        auto* copy = visible<QAbstractButton>("LoomAiCopyDiagnosticRunCode");
        auto* preview = control<QPlainTextEdit>("LoomAiConversationDiagnosticsJson");
        const auto document = QJsonDocument::fromJson(preview->toPlainText().toUtf8());
        const auto data = document.object().value("runs").toArray();
        verify(copy && preview->isReadOnly() && data.size() == statuses.size() && chooser->count() == data.size(),
               "invalid diagnostics preview");
        QStringList codes;
        for (int i = 0; i < statuses.size(); ++i) {
            chooser->setCurrentIndex(i);
            const auto row = data[i].toObject();
            verify(row.value("status") == statuses[statuses.size() - 1 - i] && row.value("inherited").toBool() == inherited,
                   "diagnostic order or inheritance mismatch");
            if (inherited) {
                verify(!copy->isEnabled() && control<QLabel>("LoomAiDiagnosticRunCode")->text().isEmpty(),
                       "inherited a foreign run code");
                continue;
            }
            const auto code = control<QLabel>("LoomAiDiagnosticRunCode")->text();
            const QUuid uuid(code);
            verify(copy->isEnabled() && uuid.version() == QUuid::Random && uuid.toString(QUuid::WithoutBraces) == code &&
                   !codes.contains(code), "invalid or repeated run code");
            copy->click();
            verify(QApplication::clipboard()->text() == code, "copy did not return the selected diagnostic code");
            codes.prepend(code);
        }
        if (!name.isEmpty()) {
            const auto path = root.filePath(name + ".json");
            click("LoomAiExportConversationDiagnostics");
            auto* picker = control<QFileDialog>("LoomAiConversationDiagnosticsPath");
            picker->setDirectory(root.path());
            picker->selectFile(path);
            static_cast<QDialog*>(picker)->accept();
            until([&] { return QFile::exists(path); }, "diagnostics were not exported");
            verify(load(path) == document.toJson(QJsonDocument::Indented), "export differs from the displayed diagnostics");
        }
        return codes;
    }
    void command(SessionCommand command)
    {
        settled(sessions.invoke([command](SessionPort& port) { return port.command(command); }));
    }
    template<class T> T* visible(const char* name) const
    {
        for (auto* child : host.chat()->findChildren<T*>(QString::fromLatin1(name)))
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
    InstalledHost& host;
    QDir root;
    QString model, endpoint;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> observer;
};
} // namespace

InstalledHost::OutputSupport diagnosticOutput(const QString& workspace, const QString& stage)
{
    const auto path = QDir::cleanPath(workspace);
    const auto data = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    verify(QApplication::platformName() == "offscreen" && QStandardPaths::isTestModeEnabled() &&
           QFileInfo(path).canonicalFilePath() == path && QDir::currentPath() == path && data.startsWith(path + "/") &&
           QDir(path).dirName().startsWith("dg-") && QDir(path).exists("private-diagnostic-test"),
           "diagnostic tests require a private offscreen profile and clipboard");
    return stage == "--diagnostics-unavailable" ? InstalledHost::OutputSupport::Unavailable : InstalledHost::OutputSupport::Archived;
}

void exerciseDiagnostics(InstalledHost& host, const QDir& packages, const QDir& root, const QString& model,
                         unsigned short port, const QString& stage)
{
    if (stage.startsWith("--diagnostics-store-")) {
        const auto name = stage.section('-', 4, 4);
        const bool cold = stage.endsWith("-cold");
        verify(port && model == "PRIVATE-MODEL" && (name == "alpha" || name == "beta" || name == "explicit"),
               "unexpected history location");
        if (name == "alpha" && !cold)
            host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        if (name == "explicit" && !cold) host.configureHistory(root.filePath("explicit"));
        host.showChat();
        Diagnostics(host, root, model, port).location(name, cold);
        return;
    }
    verify(port && model == "PRIVATE-MODEL" && (stage == "--diagnostics-live" || stage == "--diagnostics-cold" ||
           stage == "--diagnostics-unavailable"), "unexpected diagnostic fixture");
    if (stage != "--diagnostics-cold") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(root.filePath("history"));
    }
    host.showChat();
    Diagnostics test(host, root, model, port);
    if (stage == "--diagnostics-cold") test.reopen();
    else test.send(stage == "--diagnostics-unavailable");
    std::cout << stage.toStdString() << " passed\n" << std::flush;
}
