#include "installed_read.hpp"
#include "installed_chat.hpp"
#include "installed_files.hpp"

#include <loom_ai/workspace_read_tool.hpp>

#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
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
} // namespace

void exerciseAgentWorkspaceRead(InstalledHost& host, const QString& root, const QString& evidence, bool reopen)
{
    const QDir trial(root);
    const QDir screenshots(evidence);
    if (reopen) {
        selectInstalledWorkspace(host, workspace);
        auto* sessions = control<QListWidget>(host, "loomAiSessions");
        until([&] { return sessions->count() == 1; }, "cold workspace reopen did not restore one read conversation");
        sessions->setCurrentRow(0);
        expectCompleted(host);
        return;
    }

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
    control<QPushButton>(host, "loomAiConfirmWorkspaceSearch")->click();

    auto* approval = control<QFrame>(host, "loomAiApproval");
    until([&] { return displays(*approval, {needle, "north", model, endpoint}); },
          "local model did not request the expected search approval", 65000);
    observeQuiet();
    const auto initial = receipt(trial, workspaceSearchToolName);
    verify(initial.value("status") == "awaiting" && initial.value("harnessApproved") == false &&
           initial.value("ownerCheckout") == false && receipt(trial, workspaceReadToolName).isEmpty(),
           "search or file read ran before the first decision");
    host.capture(screenshots.filePath("agent-read-search-approval.png"));
    markApproval(trial, "search-allowed");
    control<QPushButton>(host, "loomAiAllow")->click();

    until([&] { return displays(*approval, {file, QStringLiteral("起始行：3"), model, endpoint}); },
          "local model did not request separate approval for the discovered file", 65000);
    observeQuiet();
    const auto searched = receipt(trial, workspaceSearchToolName);
    const auto proposed = receipt(trial, workspaceReadToolName);
    verify(searched.value("status") == "completed" && searched.value("ownerCheckout") == true &&
           proposed.value("status") == "awaiting" && proposed.value("ownerCheckout") == false &&
           proposed.value("harnessApproved") == false && proposed.value("run") == searched.value("run") &&
           proposed.value("action") != searched.value("action") && proposed.value("wireCallId") != searched.value("wireCallId"),
           "read checkout, approval or receipt was not independent of the search receipt");
    host.capture(screenshots.filePath("agent-read-file-approval.png"));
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
    host.capture(screenshots.filePath("agent-read-answer.png"));
}
