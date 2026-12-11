#include "installed_read.hpp"
#include "installed_chat.hpp"
#include "installed_files.hpp"

#include <loom_ai/workspace_read_tool.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QPointer>
#include <QSaveFile>
#include <QTextDocument>
#include <algorithm>

namespace {
using namespace loom_ai::ports;
const auto workspace = QStringLiteral("Workspace read verification");
const auto file = QStringLiteral("north/readback.md");
const auto needle = QStringLiteral("LoomReadNeedle");
const auto code = QStringLiteral("81273564");

QString readText(const QString& path)
{
    QFile input(path);
    verify(input.open(QIODevice::ReadOnly), "could not access the isolated read fixture");
    return QString::fromUtf8(input.readAll()).trimmed();
}

bool displays(QWidget& widget, const QStringList& expected)
{
    const auto labels = widget.findChildren<QLabel*>();
    return widget.isVisible() && std::any_of(labels.cbegin(), labels.cend(), [&](const auto* label) {
        return label->isVisible() && std::all_of(expected.cbegin(), expected.cend(), [&](const auto& value) {
            return !value.isEmpty() && label->text().contains(value);
        });
    });
}

QJsonObject receipt(const QDir& trial, const QString& tool)
{
    const QDir journal(trial.filePath("journal"));
    QJsonObject found;
    for (const auto& name : journal.entryList({"*.json"}, QDir::Files)) {
        const auto row = QJsonDocument::fromJson(readText(journal.filePath(name)).toUtf8()).object();
        if (row.value("name") != tool) continue;
        verify(found.isEmpty(), "one Run received more than one receipt for the same tool");
        found = row;
    }
    return found;
}

void markApproval(const QDir& trial, const QString& name)
{
    QSaveFile file(trial.filePath(name));
    verify(file.open(QIODevice::WriteOnly) && file.write("1") == 1 && file.commit(),
           "could not record the installed user's decision");
}

void observeQuiet()
{
    QElapsedTimer timer;
    timer.start();
    until([&] { return timer.elapsed() >= 250; }, "could not observe the pending approval");
}

void selectScope(InstalledHost& host)
{
    auto* mode = control<QComboBox>(host, "loomAiMode");
    auto* preset = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return mode->isEnabled() && preset->findData(workspaceSearchPreset) >= 0; },
          "installed Agent did not offer the workspace search preset");
    mode->setCurrentIndex(1);
    const auto index = preset->findData(workspaceSearchPreset);
    preset->setCurrentIndex(index);
    verify(QMetaObject::invokeMethod(preset, "activated", Q_ARG(int, index)), "could not select the workspace search preset");
    openInstalledFilePanel(host);
    selectInstalledFile(host, "north");
    auto* scope = control<QComboBox>(host, "loomAiWorkspaceSearchScope");
    until([&] { return scope->isVisible() && scope->isEnabled() && scope->itemText(1).contains("north"); },
          "workspace read scope is outside the selected folder");
    scope->setCurrentIndex(1);
}

void expectCompleted(InstalledHost& host)
{
    until([&] {
        return answersWith(host, code) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden() &&
               control<QPushButton>(host, "loomAiOpenWorkspaceSearchResults")->isEnabled();
    }, "same-Run workspace read did not deliver the scoped final answer and result card", 65000);
}
void reopenWorkspaceRead(InstalledHost& host, bool searchCard = true)
{
    selectInstalledWorkspace(host, workspace);
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "cold workspace reopen did not restore one read conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    if (searchCard) expectCompleted(host);
    else until([&] { return answersWith(host, code) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
               "cold workspace did not restore the original bounded answer");
}

void runWorkspaceRead(InstalledHost& host, const QDir& trial, const QDir& screenshots, bool artifact = false, bool retainRead = false)
{
    const auto capture = [&](const QString& label) {
        host.capture(screenshots.filePath((retainRead ? "read-artifact-reuse-" : artifact ? "agent-artifact-" : "agent-read-") + label + ".png"));
    };
    until([&] { return host.published<WorkspaceReadToolPort>(workspaceReadToolKey); },
          "Harness did not publish the installed workspace read service");
    createInstalledWorkspace(host, QStringLiteral("Separate root"));
    openInstalledFilePanel(host);
    chooseInstalledWorkspaceRoot(host, trial.filePath("other-root"));
    selectInstalledFile(host, "other-root-only.md");

    createInstalledWorkspace(host, workspace);
    openInstalledFilePanel(host);
    chooseInstalledWorkspaceRoot(host, trial.filePath("records"));
    selectScope(host);

    const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    control<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(readText(trial.filePath("read-prompt.txt")));
    auto* send = control<QPushButton>(host, "loomAiSend");
    until([&] { return send->isEnabled(); }, "scoped Agent read could not start its discovery");
    send->click();
    auto* consent = control<QDialog>(host, "loomAiWorkspaceSearchConsent");
    verify(displays(*consent, {"north", model, endpoint}), "search consent lost its selected scope or the local endpoint");
    if (retainRead) markApproval(trial, "search-scope-allowed");
    control<QPushButton>(host, "loomAiConfirmWorkspaceSearch")->click();

    auto* approval = control<QFrame>(host, "loomAiApproval");
    until([&] { return displays(*approval, {needle, "north", model, endpoint}); },
          "local model did not request the expected search approval", 65000);
    if (retainRead) {
        const auto* retain = host.chat()->findChild<QCheckBox*>("loomAiRetainWorkspaceReadArtifact");
        verify(!retain || !retain->isVisible(), "the search approval offered retention of a full file");
    }
    observeQuiet();
    const auto initial = receipt(trial, workspaceSearchToolName);
    verify(initial.value("status") == "awaiting" && initial.value("harnessApproved") == false &&
           initial.value("ownerCheckout") == false && receipt(trial, workspaceReadToolName).isEmpty(),
           "search or file read ran before the first decision");
    capture("search-approval");
    markApproval(trial, "search-allowed");
    control<QPushButton>(host, "loomAiAllow")->click();

    const auto chosenPath = trial.filePath("read-path.txt");
    until([&] {
        if (artifact && !QFileInfo::exists(chosenPath)) return false;
        const auto path = artifact ? readText(chosenPath) : file;
        return displays(*approval, {path, QStringLiteral("起始行：3"), model, endpoint});
    }, "local model did not request separate approval for the discovered file", 65000);
    observeQuiet();
    const auto searched = receipt(trial, workspaceSearchToolName);
    const auto proposed = receipt(trial, workspaceReadToolName);
    verify(searched.value("status") == "completed" && searched.value("ownerCheckout") == true &&
           proposed.value("status") == "awaiting" && proposed.value("ownerCheckout") == false &&
           proposed.value("harnessApproved") == false && proposed.value("run") == searched.value("run") &&
           proposed.value("action") != searched.value("action") &&
           (artifact || proposed.value("wireCallId") != searched.value("wireCallId")),
           "read checkout, approval or receipt was not independent of the search receipt");
    if (retainRead) {
        auto* retain = control<QCheckBox>(host, "loomAiRetainWorkspaceReadArtifact");
        const QDir stored(trial.filePath("journal/workspace-read-artifacts"));
        verify(retain->isVisible() && retain->isEnabled() && !retain->isChecked() && stored.entryList(QDir::Files).isEmpty(),
               "retention was missing, selected by default, or saved before the read decision");
        retain->click();
        verify(retain->isChecked() && stored.entryList(QDir::Files).isEmpty(),
               "toggling retention alone read or persisted a file");
    }
    capture("file-approval");
    markApproval(trial, "read-allowed");
    control<QPushButton>(host, "loomAiAllow")->click();

    expectCompleted(host);
    verify(receipt(trial, workspaceSearchToolName) == searched,
           "the file read overwrote the existing search receipt");
    const auto read = receipt(trial, workspaceReadToolName);
    verify(read.value("run") == searched.value("run") && read.value("action") == proposed.value("action") &&
           read.value("status") == "completed" && read.value("ownerCheckout") == true &&
           read.value("harnessApproved") == true && read.value("fileSha256").toString().size() == 64 &&
           read.value("resultSha256").toString().size() == 64,
           "completed read did not leave an independently verifiable receipt");
    capture("answer");
}

void openArtifactResult(InstalledHost& host, QStringList paths, const QString& target, bool compact)
{
    control<QPushButton>(host, "loomAiOpenWorkspaceSearchResults")->click();
    QDialog* dialog = nullptr;
    QListWidget* hits = nullptr;
    until([&] {
        const auto dialogs = host.chat()->findChildren<QDialog*>("loomAiWorkspaceSearchResults");
        for (auto* current : dialogs) {
            if (!current->isVisible()) continue;
            dialog = current;
            hits = dialog->findChild<QListWidget*>("loomAiWorkspaceSearchResultRows");
            return hits && hits->isVisible() && hits->count() == paths.size();
        }
        return false;
    }, "result card did not restore the expected number of saved matches");
    verify(displays(*dialog, {needle, QString::number(paths.size())}) &&
           displays(*dialog, {QStringLiteral("部分结果")}) == compact,
           "the result card did not distinguish full and partial matches");

    QStringList actual;
    for (int row = 0; row < hits->count(); ++row) actual << hits->item(row)->text();
    for (auto& path : paths) path += QStringLiteral(" · 第 3 行");
    const auto row = actual.indexOf(target + QStringLiteral(" · 第 3 行"));
    actual.sort();
    paths.sort();
    verify(actual == paths, "result card lost saved paths, returned a new match, or changed line numbers");
    verify(row >= 0, "the selected saved match was not present");
    hits->setCurrentRow(row);
    control<QPushButton>(host, "loomAiOpenWorkspaceSearchMatch")->click();
}

void expectArtifactPreview(InstalledHost& host, const QDir& trial, const QString& path)
{
    const auto expected = readText(trial.filePath("records/" + path));
    until([&] {
        auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
        const auto cursor = preview->textCursor();
        return preview->isVisible() && preview->toPlainText().trimmed() == expected &&
               cursor.blockNumber() == 2 && cursor.selectedText() == needle;
    }, "saved artifact match did not reopen the exact file, line and selection");
}
} // namespace

void exerciseAgentWorkspaceRead(InstalledHost& host, const QString& root, const QString& evidence, bool reopen)
{
    if (reopen) reopenWorkspaceRead(host);
    else runWorkspaceRead(host, QDir(root), QDir(evidence));
}

void exerciseAgentWorkspaceArtifact(InstalledHost& host, const QString& root, const QString& evidence, const QString& phase)
{
    const QDir trial(root);
    const QDir screenshots(evidence);
    if (phase.startsWith("live-")) runWorkspaceRead(host, trial, screenshots, true);
    else reopenWorkspaceRead(host);

    const bool legacy = phase.startsWith("legacy-");
    const auto paths = readText(trial.filePath(legacy ? "projected-matches.txt" : "full-matches.txt")).split('\n');
    const auto target = readText(trial.filePath(legacy ? "read-path.txt" : "artifact-preview-path.txt"));
    openArtifactResult(host, paths, target, legacy);
    expectArtifactPreview(host, trial, target);
    host.capture(screenshots.filePath(phase + "-preview.png"));

    if (phase.startsWith("restore-")) {
        const auto stale = readText(trial.filePath("stale-artifact-preview-path.txt"));
        QSaveFile replacement(trial.filePath("records/" + stale));
        const QByteArray bytes = "Notebook\nUpdated after the committed search.\nLoomReadNeedle new content.\n";
        verify(replacement.open(QIODevice::WriteOnly) && replacement.write(bytes) == bytes.size() && replacement.commit(),
               "could not update the isolated source after artifact recovery");
        openArtifactResult(host, paths, stale, false);
        until([&] {
            auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
            auto* status = control<QLabel>(host, "loomAiFileStatus");
            return preview->isVisible() && preview->toPlainText().isEmpty() && status->text().contains(QStringLiteral("重新搜索"));
        }, "the restored artifact opened replacement bytes instead of rejecting a stale digest");
        host.capture(screenshots.filePath("restored-agent-workspace-artifact-stale.png"));
    }
}

namespace {
const auto artifactSnippet = QStringLiteral("冷启动选定行：Snippet code: 72843109.");
const auto snippetAnswer = QStringLiteral("72843109");
const auto snippetQuestion = QStringLiteral("Reply with exactly the digits after Snippet code in the selected material.");

QDialog* openRetainedRead(InstalledHost& host, const QDir& trial)
{
    auto* affordance = control<QPushButton>(host, "loomAiOpenWorkspaceReadArtifact");
    verify(affordance->isVisible() && affordance->isEnabled(), "the completed parent Run lacked its local read card");
    affordance->click();
    QDialog* dialog = nullptr;
    QPlainTextEdit* editor = nullptr;
    const auto expected = readText(trial.filePath("original-snapshot.txt"));
    until([&] {
        for (auto* candidate : host.chat()->findChildren<QDialog*>("loomAiWorkspaceReadArtifact")) {
            if (!candidate->isVisible()) continue;
            dialog = candidate;
            editor = dialog->findChild<QPlainTextEdit*>("loomAiWorkspaceReadArtifactText");
            return editor && editor->isReadOnly() && editor->isVisible() && editor->toPlainText().trimmed() == expected;
        }
        return false;
    }, "local read card did not recover the exact original snapshot from its authorization");
    return dialog;
}

void chooseSnippet(QDialog& dialog)
{
    auto* editor = dialog.findChild<QPlainTextEdit*>("loomAiWorkspaceReadArtifactText");
    auto* use = dialog.findChild<QPushButton*>("loomAiUseWorkspaceReadExcerpt");
    verify(editor && use && !use->isEnabled(), "local artifact could be sent without selecting a section");
    editor->selectAll();
    verify(!use->isEnabled(), "full oversized artifact could be sent as a selection");
    const auto selection = editor->document()->find(artifactSnippet, 0, QTextDocument::FindCaseSensitively);
    verify(selection.hasSelection() && selection.selectedText() == artifactSnippet, "cold preview lost its exact UTF-8 section");
    editor->setTextCursor(selection);
    until([&] { return use->isEnabled(); }, "the bounded local selection could not be marked as material");
}
}

void exerciseReadArtifactReuse(InstalledHost& host, const QString& root, const QString& evidence, bool reopen)
{
    const QDir trial(root);
    const QDir screenshots(evidence);
    if (!reopen) {
        runWorkspaceRead(host, trial, screenshots, false, true);
        until([&] {
            const auto* card = host.chat()->findChild<QPushButton*>("loomAiOpenWorkspaceReadArtifact");
            return card && card->isVisible() && card->isEnabled();
        }, "explicit retained read did not create a local result card");
        return;
    }

    verify(!QFileInfo::exists(trial.filePath("records/" + file)), "the original source was still present after cold restart");
    reopenWorkspaceRead(host, false);
    auto* draft = control<QLabel>(host, "loomAiMaterial");
    auto* input = control<QPlainTextEdit>(host, "loomAiPrompt");
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    auto* send = control<QPushButton>(host, "loomAiSend");
    auto* cancelled = openRetainedRead(host, trial);
    chooseSnippet(*cancelled);
    cancelled->reject();
    verify(!draft->isVisible() && !consent->isVisible(), "closing a selection attached local content to the draft");

    selectInstalledWorkspace(host, QStringLiteral("Separate root"));
    until([&] {
        const auto* card = host.chat()->findChild<QPushButton*>("loomAiOpenWorkspaceReadArtifact");
        return control<QComboBox>(host, "loomAiWorkspace")->currentText() == QStringLiteral("Separate root") &&
               (!card || !card->isVisible()) && !draft->isVisible();
    }, "another workspace acquired the retained read or a draft reference");
    reopenWorkspaceRead(host, false);
    QPointer<QDialog> preview(openRetainedRead(host, trial));
    verify(preview->grab().save(screenshots.filePath("read-artifact-reuse-cold-preview.png")),
           "could not capture the freshly authorized retained read");
    chooseSnippet(*preview);
    preview->findChild<QPushButton*>("loomAiUseWorkspaceReadExcerpt")->click();
    until([&] {
        return (!preview || !preview->isVisible()) && draft->isVisible() && consent->isVisible();
    }, "the exact excerpt did not enter the current direct-answer draft");
    input->setPlainText(snippetQuestion);
    verify(!consent->isChecked() && !send->isEnabled(), "the tool's previous approval authorized a new direct send");
    send->click();
    verify(input->toPlainText() == snippetQuestion && control<QPushButton>(host, "loomAiStop")->isHidden(),
           "an unapproved excerpt created a direct Run");
    consent->click();
    verify(send->isEnabled(), "independently approved selection did not permit direct send");
    markApproval(trial, "snippet-allowed");
    send->click();
    for (auto* history : host.chat()->findChildren<QDialog*>("loomAiHistoryConsent")) {
        if (!history->isVisible()) continue;
        auto* omit = history->findChild<QPushButton*>("loomAiOmitHistory");
        verify(omit && omit->isEnabled(), "could not omit earlier conversation content");
        omit->click();
        break;
    }
    until([&] {
        return answersWith(host, snippetAnswer) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden() &&
               !draft->isVisible() && !consent->isVisible();
    }, "the independently approved short excerpt did not complete and consume its draft", 65000);
}
