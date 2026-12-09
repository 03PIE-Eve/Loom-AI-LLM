#include "installed_workspace_search.hpp"
#include "installed_chat.hpp"
#include "installed_files.hpp"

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
#include <loom_ai/agent_presets.hpp>
#include <loom_ai/workspace_search_tool.hpp>

namespace {
using namespace loom_ai::ports;
const auto workspace = QStringLiteral("Search verification");
const auto query = QStringLiteral("LoomSearchNeedle");
const auto code = QStringLiteral("63287541");
const auto resultPath = QStringLiteral("north/entry.md");

QString readText(const QDir& trial, const QString& name)
{
    QFile file(trial.filePath(name));
    verify(file.open(QIODevice::ReadOnly), "could not read the isolated workspace search fixture");
    return QString::fromUtf8(file.readAll()).trimmed();
}

void observeQuiet()
{
    QElapsedTimer timer;
    timer.start();
    until([&] { return timer.elapsed() >= 250; }, "could not observe a quiet model interval");
}

bool hasScopeLabel(QWidget& panel)
{
    const auto labels = panel.findChildren<QLabel*>();
    const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    return !endpoint.isEmpty() && std::any_of(labels.cbegin(), labels.cend(), [&](const auto* label) {
        return label->text().contains("north") && label->text().contains(endpoint) && label->text().contains(model);
    });
}

QVector<QJsonObject> receipts(const QDir& trial)
{
    const QDir journal(trial.filePath("journal"));
    QVector<QJsonObject> found;
    for (const auto& name : journal.entryList({"*.json"}, QDir::Files)) {
        const auto receipt = QJsonDocument::fromJson(readText(journal, name).toUtf8()).object();
        if (receipt.value("name") == workspaceSearchToolName) found.append(receipt);
    }
    return found;
}

int receiptsWith(const QDir& trial, const char* status, bool checkedOut)
{
    const auto all = receipts(trial);
    return int(std::count_if(all.cbegin(), all.cend(), [&](const auto& receipt) {
        return receipt.value("status") == status && receipt.value("ownerCheckout").toBool() == checkedOut;
    }));
}

void chooseSearchPreset(InstalledHost& host)
{
    auto* mode = control<QComboBox>(host, "loomAiMode");
    auto* preset = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return mode->isEnabled() && preset->findData(workspaceSearchPreset) >= 0; },
          "workspace search preset was not offered after binding the published tool");
    mode->setCurrentIndex(1);
    const auto index = preset->findData(workspaceSearchPreset);
    preset->setCurrentIndex(index);
    verify(QMetaObject::invokeMethod(preset, "activated", Q_ARG(int, index)), "could not select the workspace search preset");
    openInstalledFilePanel(host);
    selectInstalledFile(host, "north");
    auto* scope = control<QComboBox>(host, "loomAiWorkspaceSearchScope");
    until([&] { return scope->isVisible() && scope->isEnabled() && scope->itemText(1).contains("north"); },
          "search scope did not reflect the selected workspace folder");
    scope->setCurrentIndex(1);
}

void requestApproval(InstalledHost& host, const QString& prompt)
{
    control<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(prompt);
    auto* send = control<QPushButton>(host, "loomAiSend");
    until([&] { return send->isEnabled(); }, "scoped Agent search could not be started");
    send->click();
    auto* confirmation = control<QDialog>(host, "loomAiWorkspaceSearchConsent");
    verify(confirmation->isVisible() && hasScopeLabel(*confirmation), "search confirmation lost its folder, model or endpoint");
    control<QPushButton>(host, "loomAiConfirmWorkspaceSearch")->click();
    auto* approval = control<QFrame>(host, "loomAiApproval");
    until([&] { return approval->isVisible(); }, "local model did not propose the authorized workspace search", 65000);
    verify(hasScopeLabel(*approval), "tool approval lost its authorized directory or provider");
    const auto detail = approval->findChildren<QLabel*>();
    verify(std::any_of(detail.cbegin(), detail.cend(), [](const auto* label) { return label->text().contains(query); }),
           "tool approval did not display the model's literal query");
}

void openResult(InstalledHost& host)
{
    auto* results = control<QPushButton>(host, "loomAiOpenWorkspaceSearchResults");
    verify(results->isEnabled(), "workspace search results action is unavailable");
    results->click();
    auto* hits = control<QListWidget>(host, "loomAiWorkspaceSearchResultRows");
    verify(hits->isVisible() && hits->count() == 1 &&
           hits->item(0)->text() == QStringLiteral("%1 · 第 3 行").arg(resultPath),
           "result card did not retain the authorized hit and line number");
    hits->setCurrentRow(0);
    control<QPushButton>(host, "loomAiOpenWorkspaceSearchMatch")->click();
}

void expectPreview(InstalledHost& host)
{
    auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
    until([&] {
        return preview->isVisible() && preview->textCursor().blockNumber() + 1 == 3 &&
               preview->textCursor().selectedText() == query && preview->toPlainText().contains(code);
    }, "opening the card did not preview the verified line and literal query");
}
}

void seedAgentWorkspaceSearch(InstalledHost& host)
{
    createInstalledWorkspace(host, workspace);
    submit(host, QStringLiteral("Reply with exactly 49. Do not repeat AGENT_WORKSPACE_PRIVATE_SEED."));
    until([&] { return answersWith(host, "49") == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
          "standalone direct question did not establish the prior history", 65000);
}

void exerciseAgentWorkspaceSearch(InstalledHost& host, const QString& path, const QString& evidence, const QString& phase)
{
    const QDir trial(path);
    auto* sessions = control<QListWidget>(host, "loomAiSessions");
    if (phase == "legacy-agent-workspace-search") {
        until([&] { return host.published<AgentPresetPort>(agentPresetsKey) &&
                           control<QComboBox>(host, "loomAiAgentPreset")->findData("analysis") >= 0; },
              "earlier Harness did not retain ordinary Agent presets");
        verify(!host.published<WorkspaceSearchToolPort>(workspaceSearchToolKey) &&
               control<QComboBox>(host, "loomAiAgentPreset")->findData(workspaceSearchPreset) == -1,
               "earlier Harness advertised the workspace tool");
        return;
    }
    if (phase == "live-agent-workspace-search") {
        openInstalledFilePanel(host);
        chooseInstalledWorkspaceRoot(host, trial.filePath("records"));
        chooseSearchPreset(host);
        requestApproval(host, readText(trial, "deny-prompt.txt"));
        observeQuiet();
        verify(receiptsWith(trial, "awaiting", false) == 1 && receipts(trial).size() == 1,
               "a search crossed its approval boundary");
        control<QPushButton>(host, "loomAiDeny")->click();
        until([&] { return control<QPushButton>(host, "loomAiStop")->isHidden() && receiptsWith(trial, "denied", false) == 1; },
              "denied workspace search did not settle without a checkout");

        chooseSearchPreset(host);
        requestApproval(host, readText(trial, "allow-prompt.txt"));
        observeQuiet();
        verify(receiptsWith(trial, "awaiting", false) == 1 && receipts(trial).size() == 2,
               "approved trial crossed its search boundary before the decision");
        host.capture(QDir(evidence).filePath("agent-search-approval.png"));
        QSaveFile marker(trial.filePath("allow-pressed"));
        verify(marker.open(QIODevice::WriteOnly) && marker.write("1") == 1 && marker.commit(),
               "could not record the user's search decision for the wire audit");
        control<QPushButton>(host, "loomAiAllow")->click();
        until([&] { return answersWith(host, code) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden() &&
                           receiptsWith(trial, "completed", true) == 1; },
              "approved search did not complete with the scoped verification number", 65000);
        openResult(host);
        expectPreview(host);
        host.capture(QDir(evidence).filePath("agent-search-verified-line.png"));
        return;
    }

    selectInstalledWorkspace(host, workspace);
    until([&] { return sessions->count() == 1; }, "cold reopen did not retain the workspace conversation");
    sessions->setCurrentRow(0);
    until([&] { return answersWith(host, code) == 1; }, "cold reopen lost the approved search answer");
    openResult(host);
    expectPreview(host);
    QSaveFile replacement(trial.filePath("records/" + resultPath));
    const QByteArray changed = "Notebook\nSelected entry\nLoomSearchNeedle changed revision.\n";
    verify(replacement.open(QIODevice::WriteOnly) && replacement.write(changed) == changed.size() && replacement.commit(),
           "could not replace the isolated search fixture after reopening");
    openResult(host);
    auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
    const auto* status = control<QLabel>(host, "loomAiFileStatus");
    until([&] { return preview->toPlainText().isEmpty() && status->text().contains(QStringLiteral("重新搜索")); },
          "an earlier receipt opened the replacement bytes");
    verify(!control<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled(), "stale search bytes were available to attach");
    host.capture(QDir(evidence).filePath("agent-search-reopen-stale.png"));
}
