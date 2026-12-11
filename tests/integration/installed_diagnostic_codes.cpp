#include "installed_diagnostic_codes.hpp"
#include "installed_chat.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
namespace ui = plugin_runtime::ui;
const auto mainConversation = QStringLiteral("PRIVATE-CONVERSATION-ID-MAIN");
const auto otherConversation = QStringLiteral("PRIVATE-CONVERSATION-ID-OTHER");
const auto clipboardSentinel = QStringLiteral("diagnostics fixture untouched clipboard");
const auto llmSource = QStringLiteral("plugin/loom.ai.llm");
const QRegularExpression outputLine(QStringLiteral(
    "\\AAI run ([0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}) (started|completed|cancelled|failed|interrupted)\\z"));

const QStringList redactedKeys{"approvalDenied", "approvalRequested", "index", "inherited", "mode",
                               "modelUsage", "retry", "status", "toolFailure"};

QTreeWidgetItem* session(const InstalledHost& host, const QString& id)
{
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toString() == id) return *it;
    return nullptr;
}

void chooseConversation(const InstalledHost& host, const QString& id)
{
    auto* item = session(host, id);
    verify(item, "the installed fixture conversation was not present");
    control<QTreeWidget>(host, "loomAiSessions")->setCurrentItem(item);
}

QDialog* openDiagnostics(const InstalledHost& host)
{
    QApplication::clipboard()->setText(clipboardSentinel);
    auto* statistics = control<QPushButton>(host, "loomAiConversationStatistics");
    until([&] { return statistics->isVisible() && statistics->isEnabled(); }, "the fixture conversation has no statistics");
    statistics->click();
    auto* button = control<QPushButton>(host, "loomAiOpenConversationDiagnostics");
    verify(button->isVisible() && button->isEnabled(), "conversation diagnostics are unavailable");
    button->click();
    auto* dialog = control<QDialog>(host, "loomAiConversationDiagnostics");
    auto* preview = dialog->findChild<QPlainTextEdit*>("loomAiConversationDiagnosticsJson");
    until([&] { return dialog->isVisible() && preview && !preview->toPlainText().isEmpty(); }, "diagnostics did not restore the scoped snapshot");
    verify(QApplication::clipboard()->text() == clipboardSentinel, "opening diagnostics wrote to the clipboard");
    return dialog;
}

QJsonObject readSnapshot(QDialog* dialog, const QStringList& statuses)
{
    auto* preview = dialog->findChild<QPlainTextEdit*>("loomAiConversationDiagnosticsJson");
    const auto raw = preview->toPlainText().toUtf8();
    const auto summary = QJsonDocument::fromJson(raw).object();
    verify(summary.keys() == QStringList({"runs", "schemaVersion", "truncated"}) &&
           summary.value("schemaVersion").toInt() == 1 && !summary.value("truncated").toBool() &&
           !raw.contains("PRIVATE-") && !raw.contains("127.0.0.1") && !raw.contains("diagnostic-fixture"),
           "diagnostics changed JSON v1 or exposed one of the fixture's private values");
    const auto rows = summary.value("runs").toArray();
    verify(rows.size() == statuses.size(), "unexpected runs in the redacted diagnostic snapshot");
    for (int i = 0; i < rows.size(); ++i) {
        const auto row = rows[i].toObject();
        verify(row.keys() == redactedKeys && row.value("index").toInt() == i + 1 &&
               row.value("status").toString() == statuses[i] && row.value("mode").toString() == "direct",
               "diagnostic run metadata changed or included a private field");
    }
    return summary;
}

QString runCode(QDialog* dialog, int run, bool expected)
{
    auto* picker = dialog->findChild<QComboBox*>("loomAiDiagnosticRun");
    auto* label = dialog->findChild<QLabel*>("loomAiDiagnosticRunCode");
    auto* copy = dialog->findChild<QPushButton*>("loomAiCopyDiagnosticRunCode");
    verify(picker && label && copy && picker->findData(run) >= 0, "diagnostics have no run selection and code controls");
    QApplication::clipboard()->setText(clipboardSentinel);
    picker->setCurrentIndex(picker->findData(run));
    const auto code = label->text();
    verify(QApplication::clipboard()->text() == clipboardSentinel, "selecting a run copied without user action");
    verify(copy->isEnabled() == expected, "run code copy availability does not match the scoped run");
    if (expected) {
        verify(outputLine.match("AI run " + code + " started").hasMatch(), "run code is not a canonical lowercase UUID");
        copy->click();
        verify(QApplication::clipboard()->text() == code, "clicking Copy did not copy exactly the scoped run code");
        return code;
    }
    verify(!outputLine.match("AI run " + code + " started").hasMatch(), "a legacy run displayed a fabricated code");
    copy->click();
    verify(QApplication::clipboard()->text() == clipboardSentinel, "a legacy run copied a code");
    return {};
}

void closeDiagnostics(const InstalledHost& host, QDialog* dialog)
{
    dialog->reject();
    control<QDialog>(host, "loomAiConversationStatisticsDialog")->reject();
}

void verifyClosedScope(const QPointer<QDialog>& dialog, const QPointer<QPushButton>& copy)
{
    until([&] { return !dialog || !dialog->isVisible(); }, "switching scope did not close stale diagnostics");
    QApplication::clipboard()->setText(clipboardSentinel);
    if (copy) QMetaObject::invokeMethod(copy, "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    verify(QApplication::clipboard()->text() == clipboardSentinel, "a stale diagnostics callback copied another scope's code");
}

QList<ui::OutputEntry> diagnosticRows(const InstalledHost& host)
{
    QList<ui::OutputEntry> rows;
    for (const auto& record : host.outputEntries()) {
        const auto text = QString::fromStdString(record.text);
        const bool channel = QString::fromStdString(record.channel).section('/', -1) == "ai-diagnostics";
        if (!channel && !text.startsWith("AI run ")) continue;
        verify(channel && outputLine.match(text).hasMatch() && record.owner.has_value(),
               "host output included content outside the selected format, channel, or owner");
        rows.append(record);
    }
    return rows;
}

void verifyLiveOutput(const InstalledHost& host, const QStringList& codes, const QStringList& terminals)
{
    QList<ui::OutputEntry> rows;
    until([&] { rows = diagnosticRows(host); return rows.size() >= codes.size() * 2; }, "host output did not publish all terminal events");
    verify(rows.size() == codes.size() * 2, "host published duplicate run diagnostics");
    for (int i = 0; i < codes.size(); ++i) {
        const auto body = QStringLiteral("AI run ") + codes[i];
        const auto& start = rows[i * 2];
        const auto& end = rows[i * 2 + 1];
        verify(QString::fromStdString(start.text) == body + " started" &&
               QString::fromStdString(end.text) == body + ' ' + terminals[i] &&
               start.sequence < end.sequence && start.owner->instance == end.owner->instance &&
               start.owner->epoch == end.owner->epoch && host.outputOwnerModule(*start.owner) == "org.loom.ai.llm",
               "start and terminal output did not keep the scoped code and actual installed LLM owner");
    }
}

void releaseReply(const QDir& trial, const QString& name)
{
    QFile release(trial.filePath(name + "-release"));
    verify(release.open(QIODevice::WriteOnly) && release.write("ready") == 5 && release.flush(), "could not release the held provider fixture");
}

void waitForSettlement(const InstalledHost& host)
{
    until([&] { return control<QPushButton>(host, "loomAiStop")->isHidden() && control<QPlainTextEdit>(host, "loomAiPrompt")->isEnabled(); },
          "the diagnostic fixture run did not settle");
}

void archiveMainConversation(const InstalledHost& host, QDialog* dialog)
{
    const QPointer<QDialog> old = dialog;
    const QPointer<QPushButton> copy = dialog->findChild<QPushButton*>("loomAiCopyDiagnosticRunCode");
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    tree->scrollToItem(tree->currentItem());
    const auto position = tree->visualItemRect(tree->currentItem()).center();
    verify(QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection, Q_ARG(QPoint, position)),
           "could not invoke the session archive menu");
    auto* archive = host.chat()->findChild<QAction*>("loomAiArchive");
    verify(archive && archive->isEnabled(), "the active diagnostics session could not be archived");
    archive->trigger();
    until([&] { return !session(host, mainConversation); }, "the conversation did not leave the active scope");
    verifyClosedScope(old, copy);
    control<QCheckBox>(host, "loomAiCatalogArchived")->setChecked(true);
    until([&] { return session(host, mainConversation) != nullptr; }, "the archived scope could not recover the session");
    chooseConversation(host, mainConversation);
}

void exportJson(QDialog* dialog, const QString& path, const QJsonObject& expected)
{
    dialog->findChild<QPushButton*>("loomAiExportConversationDiagnostics")->click();
    const QPointer<QFileDialog> picker = dialog->findChild<QFileDialog*>("loomAiConversationDiagnosticsPath");
    verify(picker && QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
           "could not select the isolated diagnostic export destination");
    if (picker) picker->reject();
    QFile file(path);
    verify(file.open(QIODevice::ReadOnly) && file.readAll() == QJsonDocument(expected).toJson(QJsonDocument::Indented),
           "the diagnostic JSON export changed from the scoped v1 preview");
}

const QStringList mainStatuses{"cancelled", "failed", "completed", "completed"};

void verifyInheritedCodes(const InstalledHost& host)
{
    chooseConversation(host, mainConversation);
    QPushButton* branch = nullptr;
    until([&] {
        for (auto* answer : host.chat()->findChildren<QTextBrowser*>()) {
            if (!answer->isVisible() || !answer->toPlainText().contains("PRIVATE-ANSWER-FIRST")) continue;
            branch = answer->parentWidget()->findChild<QPushButton*>("loomAiBranch");
            if (branch && branch->isVisible() && branch->isEnabled()) return true;
        }
        return false;
    }, "the confirmed source Run had no branch action");
    branch->click();
    until([&] {
        const auto* current = control<QTreeWidget>(host, "loomAiSessions")->currentItem();
        const auto id = current ? current->data(0, Qt::UserRole).toString() : QString{};
        return !id.isEmpty() && id != mainConversation && id != otherConversation;
    }, "the branch did not create a new conversation");
    auto* dialog = openDiagnostics(host);
    const auto inherited = readSnapshot(dialog, {"completed", "completed"}).value("runs").toArray();
    verify(inherited[0].toObject().value("inherited").toBool(), "the branch omitted its inherited diagnostic row");
    runCode(dialog, 1, false);
    runCode(dialog, 2, false);
    closeDiagnostics(host, dialog);
}

void live(InstalledHost& host, const QDir& trial)
{
    chooseConversation(host, mainConversation);
    auto* dialog = openDiagnostics(host);
    readSnapshot(dialog, {"completed"});
    runCode(dialog, 1, false);
    closeDiagnostics(host, dialog);

    submit(host, "PRIVATE-PROMPT-FIRST");
    until([&] { return QFileInfo::exists(trial.filePath("first-held")) && diagnosticRows(host).size() == 1; },
          "the real installed publisher did not emit its start while the model reply was pending");
    dialog = openDiagnostics(host);
    readSnapshot(dialog, {"running", "completed"});
    const auto first = runCode(dialog, 1, true);
    runCode(dialog, 2, false);
    verify(QString::fromStdString(diagnosticRows(host).first().text) == "AI run " + first + " started",
           "the active-run UI code differed from the emitted start");
    closeDiagnostics(host, dialog);
    releaseReply(trial, "first");
    waitForSettlement(host);
    until([&] { return answersWith(host, "PRIVATE-ANSWER-FIRST") == 1; }, "the direct answer did not complete");

    submit(host, "PRIVATE-PROMPT-FAILED");
    waitForSettlement(host);
    submit(host, "PRIVATE-PROMPT-CANCELLED");
    until([&] { return QFileInfo::exists(trial.filePath("cancelled-held")); }, "the cancelled run never reached the provider");
    control<QPushButton>(host, "loomAiStop")->click();
    waitForSettlement(host);
    releaseReply(trial, "cancelled");

    dialog = openDiagnostics(host);
    readSnapshot(dialog, mainStatuses);
    const auto cancelled = runCode(dialog, 1, true);
    const auto failed = runCode(dialog, 2, true);
    verify(runCode(dialog, 3, true) == first, "terminal settlement changed the running code shown earlier");
    runCode(dialog, 4, false);
    const QPointer<QDialog> stale = dialog;
    const QPointer<QPushButton> staleCopy = dialog->findChild<QPushButton*>("loomAiCopyDiagnosticRunCode");
    runCode(dialog, 3, true);
    chooseConversation(host, otherConversation);
    verifyClosedScope(stale, staleCopy);

    submit(host, "PRIVATE-PROMPT-OTHER");
    waitForSettlement(host);
    dialog = openDiagnostics(host);
    readSnapshot(dialog, {"completed", "completed"});
    const auto other = runCode(dialog, 1, true);
    runCode(dialog, 2, false);
    closeDiagnostics(host, dialog);
    const QSet<QString> unique{first, failed, cancelled, other};
    verify(unique.size() == 4, "distinct runs shared a diagnostic code");
    verifyLiveOutput(host, {first, failed, cancelled, other}, {"completed", "failed", "cancelled", "completed"});
    verifyInheritedCodes(host);

    chooseConversation(host, mainConversation);
    dialog = openDiagnostics(host);
    runCode(dialog, 3, true);
    archiveMainConversation(host, dialog);
    dialog = openDiagnostics(host);
    const auto summary = readSnapshot(dialog, mainStatuses);
    verify(runCode(dialog, 1, true) == cancelled && runCode(dialog, 2, true) == failed && runCode(dialog, 3, true) == first,
           "the archived scope lost the original codes");
    exportJson(dialog, trial.filePath("diagnostics-live.json"), summary);
    closeDiagnostics(host, dialog);

    QFile proof(trial.filePath("diagnostic-codes-proof.json"));
    const auto owner = *diagnosticRows(host).first().owner;
    verify(proof.open(QIODevice::WriteOnly) && proof.write(QJsonDocument(QJsonObject{
        {"instance", QString::number(owner.instance.value())}, {"epoch", QString::number(owner.epoch)},
        {"run", host.outputArchive()->currentRun()}, {"codes", QJsonArray{first, failed, cancelled, other}}}).toJson()) > 0,
           "could not preserve the diagnostic proof for a cold process");
}

void cold(InstalledHost& host, const QDir& trial)
{
    QFile proof(trial.filePath("diagnostic-codes-proof.json"));
    verify(proof.open(QIODevice::ReadOnly), "could not read the prior diagnostic proof");
    const auto record = QJsonDocument::fromJson(proof.readAll()).object();
    const auto codes = record.value("codes").toArray();
    const auto run = record.value("run").toString();
    verify(codes.size() == 4 && !run.isEmpty() && diagnosticRows(host).isEmpty(),
           "cold opening did not isolate current output from old diagnostic records");

    control<QCheckBox>(host, "loomAiCatalogArchived")->setChecked(true);
    until([&] { return session(host, mainConversation) != nullptr; }, "cold open lost the archived conversation");
    chooseConversation(host, mainConversation);
    auto* dialog = openDiagnostics(host);
    const auto summary = readSnapshot(dialog, mainStatuses);
    for (int i = 0; i < 3; ++i)
        verify(runCode(dialog, i + 1, true) == codes[2 - i].toString(), "cold open changed a persisted run code");
    runCode(dialog, 4, false);
    exportJson(dialog, trial.filePath("diagnostics-cold.json"), summary);
    closeDiagnostics(host, dialog);

    const auto archive = host.outputArchive();
    int records = 0;
    const auto warnings = archive->scanDescending(run, 0, [&](const ui::detail::LogRecord& row) {
        const auto text = QString::fromStdString(row.entry.text);
        const auto channel = QString::fromStdString(row.entry.channel).section('/', -1);
        if (!text.startsWith("AI run ") && channel != "ai-diagnostics") return true;
        if (row.sourceId != llmSource || row.moduleId != "org.loom.ai.llm" ||
            !row.entry.owner || QString::number(row.entry.owner->instance.value()) != record.value("instance").toString() ||
            QString::number(row.entry.owner->epoch) != record.value("epoch").toString() ||
            channel != "ai-diagnostics" || !outputLine.match(text).hasMatch()) {
            throw std::runtime_error(QStringLiteral("Archived diagnostic changed source=%1 module=%2 channel=%3 or owner")
                .arg(row.sourceId, row.moduleId, QString::fromStdString(row.entry.channel)).toStdString());
        }
        ++records;
        return true;
    });
    verify(warnings.isEmpty() && records == 8, "the true Run Logs archive did not recover all scoped diagnostic output");

    auto* window = host.chat()->window();
    auto* previous = window->findChild<QAction*>("PluginRuntimePreviousOutput");
    verify(previous, "the installed Ela output pane did not support previous runs");
    previous->trigger();
    auto* runs = window->findChild<QComboBox*>("PluginRuntimeOutputRun");
    auto* targets = window->findChild<QComboBox*>("PluginRuntimeOutputTarget");
    auto* search = window->findChild<QLineEdit*>("PluginRuntimeOutputSearch");
    auto* output = window->findChild<QPlainTextEdit*>("WorkbenchHostOutput");
    verify(runs && runs->currentData() == run && targets && search && output, "Ela did not select the archived host run");
    const int source = targets->findData(llmSource);
    verify(source >= 0, "Ela could not select the installed LLM as the diagnostic source");
    targets->setCurrentIndex(source);
    for (const auto& code : codes) {
        search->setText(code.toString());
        const auto text = output->toPlainText();
        verify(text.count(code.toString()) == 2 && !text.contains("PRIVATE-"),
               "using a copied code in Ela did not locate precisely its two approved archived lines");
    }
}
}

void exerciseInstalledDiagnosticCodes(InstalledHost& host, const QDir& trial, bool reopen)
{
    if (reopen) cold(host, trial);
    else live(host, trial);
}

void exerciseInstalledDiagnosticCodesWithoutOutput(InstalledHost& host)
{
    verify(!host.published<ui::OutputService>("ui.output"), "the compatibility fixture unexpectedly published the output port");
    submit(host, "PRIVATE-PROMPT-FALLBACK");
    waitForSettlement(host);
    until([&] { return answersWith(host, "PRIVATE-ANSWER-FALLBACK") == 1; }, "the absent output port prevented standalone Q&A");
    auto* dialog = openDiagnostics(host);
    readSnapshot(dialog, {"completed"});
    runCode(dialog, 1, true);
    closeDiagnostics(host, dialog);
}
