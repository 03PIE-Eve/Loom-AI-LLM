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
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextBrowser>
#include <algorithm>
#include <stdexcept>
#include <loom_ai/agent_presets.hpp>
#include <loom_ai/workspace_query_tool.hpp>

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

QVector<QJsonObject> receipts(const QDir& trial, const QStringList& tools = {workspaceSearchToolName})
{
    const QDir journal(trial.filePath("journal"));
    QVector<QJsonObject> found;
    for (const auto& name : journal.entryList({"*.json"}, QDir::Files)) {
        const auto receipt = QJsonDocument::fromJson(readText(journal, name).toUtf8()).object();
        if (tools.contains(receipt.value("name").toString())) found.append(receipt);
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

void requestApproval(InstalledHost& host, const QString& prompt, const QStringList& expected = {query})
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
    for (const auto& text : expected) {
        verify(std::any_of(detail.cbegin(), detail.cend(), [&](const auto* label) { return label->text().contains(text); }),
               "tool approval did not display the expected query details");
    }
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

const auto patternPath = QStringLiteral("north/current.report.md");
const auto globPattern = QStringLiteral("**/*.report.md");
const auto regexPattern = QStringLiteral("LoomRegex[0-9]+");
const auto patternCode = QStringLiteral("24789163");
const QStringList patternTools{workspaceGlobToolName, workspaceRegexToolName};

bool hasQueryReceipt(const QDir& trial, const QString& tool, const QString& status, bool checkedOut)
{
    const auto list = receipts(trial, {tool});
    return std::any_of(list.cbegin(), list.cend(), [&](const auto& receipt) {
        return receipt.value("status") == status && receipt.value("ownerCheckout").toBool() == checkedOut &&
               receipt.value("harnessApproved").toBool() == checkedOut && receipt.value("action") == "step-1-action-1" &&
               !receipt.value("generation").toString().isEmpty() && !receipt.value("wireCallId").toString().isEmpty() &&
               receipt.value("scopeSha256").toString().size() == 64 && receipt.value("querySha256").toString().size() == 64 &&
               receipt.value("resultSha256").toString().size() == (checkedOut ? 64 : 0);
    });
}

void recordDecision(const QDir& trial, const QString& name)
{
    QSaveFile marker(trial.filePath(name));
    verify(marker.open(QIODevice::WriteOnly) && marker.write("1") == 1 && marker.commit(),
           "could not record the pattern search decision for the wire audit");
}

void openPatternResult(InstalledHost& host, WorkspaceQueryKind kind)
{
    const bool glob = kind == WorkspaceQueryKind::Glob;
    auto* chat = host.chat();
    QPushButton* results = nullptr;
    for (auto* answer : chat->findChildren<QTextBrowser*>()) {
        const auto text = answer->toPlainText();
        if (glob ? (!text.contains(patternPath) || text.contains(patternCode)) : !text.contains(patternCode)) continue;
        results = answer->parentWidget()->findChild<QPushButton*>("loomAiOpenWorkspaceSearchResults");
        if (results) break;
    }
    verify(results && results->isEnabled(), "the corresponding pattern result card is unavailable");
    results->click();
    const auto dialogs = chat->findChildren<QDialog*>("loomAiWorkspaceSearchResults");
    const auto visible = std::find_if(dialogs.cbegin(), dialogs.cend(), [](const auto* dialog) { return dialog->isVisible(); });
    verify(visible != dialogs.cend(), "the pattern result card did not open");
    auto* dialog = *visible;
    auto* hits = dialog->findChild<QListWidget*>("loomAiWorkspaceSearchResultRows");
    const auto row = glob ? patternPath : QStringLiteral("%1 · 第 3 行").arg(patternPath);
    verify(dialog->isVisible() && hits && hits->count() == 1 && hits->item(0)->text() == row,
           "pattern card did not preserve its single scoped path or match line");
    const auto labels = dialog->findChildren<QLabel*>();
    verify(std::any_of(labels.cbegin(), labels.cend(), [&](const auto* label) {
        const auto text = label->text();
        return glob ? text.contains(QStringLiteral("路径通配")) && text.contains(globPattern) :
            text.contains(QStringLiteral("正文正则")) && text.contains(regexPattern) && text.contains(globPattern);
    }), "pattern card lost its mode, expression or filter");
    hits->setCurrentRow(0);
    auto* open = dialog->findChild<QPushButton*>("loomAiOpenWorkspaceSearchMatch");
    verify(open && open->isEnabled() && open->text() == (glob ? QStringLiteral("打开文件") : QStringLiteral("打开匹配行")),
           "the result offers the wrong preview action");
    open->click();
}

void expectPatternPreview(InstalledHost& host, WorkspaceQueryKind kind)
{
    try {
        until([&] {
            const auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
            if (!preview->isVisible() || !preview->toPlainText().contains(patternCode)) return false;
            const auto cursor = preview->textCursor();
            if (kind == WorkspaceQueryKind::Glob) return !cursor.hasSelection();
            const auto target = cursor.block().position() + 3;
            return cursor.blockNumber() == 2 && cursor.selectionStart() == target && cursor.selectionEnd() == target + 17 &&
                   cursor.selectedText() == QStringLiteral("LoomRegex") + patternCode;
        }, "the pattern card did not preview the exact path or UTF-16 match");
    } catch (const std::runtime_error& error) {
        const auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
        const auto* status = control<QLabel>(host, "loomAiFileStatus");
        const auto* workbench = control<QLabel>(host, "loomAiStatus");
        const auto cursor = preview->textCursor();
        throw std::runtime_error(QStringLiteral("%1 [%2, visible=%3, length=%4, line=%5, selected=%6, file status=%7, page status=%8]")
            .arg(QString::fromUtf8(error.what()), kind == WorkspaceQueryKind::Glob ? QStringLiteral("glob") : QStringLiteral("regex"))
            .arg(preview->isVisible()).arg(preview->toPlainText().size()).arg(cursor.blockNumber() + 1)
            .arg(cursor.selectedText().size()).arg(status->text(), workbench->text()).toStdString());
    }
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
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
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
    until([&] { return sessions->topLevelItemCount() == 1; }, "cold reopen did not retain the workspace conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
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

void exerciseAgentWorkspaceQuery(InstalledHost& host, const QString& path, const QString& evidence, bool reopen)
{
    const QDir trial(path);
    const QDir screenshots(evidence);
    const QStringList globDetails{QStringLiteral("路径通配"), globPattern, QStringLiteral("相对文件路径")};
    const QStringList regexDetails{QStringLiteral("正文正则"), regexPattern, QStringLiteral("路径筛选"), globPattern,
                                   QStringLiteral("匹配节录")};
    const auto complete = [&] { return control<QPushButton>(host, "loomAiStop")->isHidden(); };
    const auto resultCards = [&] { return host.chat()->findChildren<QPushButton*>("loomAiOpenWorkspaceSearchResults").size(); };
    if (!reopen) {
        until([&] { return host.published<WorkspaceQueryToolPort>(workspaceQueryToolKey); },
              "Harness did not publish the workspace query service");
        openInstalledFilePanel(host);
        chooseInstalledWorkspaceRoot(host, trial.filePath("records"));
        chooseSearchPreset(host);
        requestApproval(host, readText(trial, "deny-prompt.txt"), globDetails);
        observeQuiet();
        verify(receipts(trial, patternTools).size() == 1 && hasQueryReceipt(trial, workspaceGlobToolName, "awaiting", false),
               "the denied glob crossed the approval boundary");
        control<QPushButton>(host, "loomAiDeny")->click();
        until([&] { return complete() && hasQueryReceipt(trial, workspaceGlobToolName, "denied", false); },
              "the glob denial did not settle without a checkout");
        verify(resultCards() == 0, "denying a glob left a result card");

        chooseSearchPreset(host);
        requestApproval(host, readText(trial, "glob-prompt.txt"), globDetails);
        observeQuiet();
        verify(receipts(trial, patternTools).size() == 2 && hasQueryReceipt(trial, workspaceGlobToolName, "awaiting", false),
               "the approved glob crossed its decision boundary early");
        host.capture(screenshots.filePath("agent-query-glob-approval.png"));
        recordDecision(trial, "glob-pressed");
        control<QPushButton>(host, "loomAiAllow")->click();
        until([&] { return complete() && answersWith(host, patternPath) == 1 && resultCards() == 1 &&
                           hasQueryReceipt(trial, workspaceGlobToolName, "completed", true); },
              "the approved glob did not complete with the scoped path", 65000);
        openPatternResult(host, WorkspaceQueryKind::Glob);
        expectPatternPreview(host, WorkspaceQueryKind::Glob);
        host.capture(screenshots.filePath("agent-query-glob-preview.png"));

        chooseSearchPreset(host);
        requestApproval(host, readText(trial, "regex-prompt.txt"), regexDetails);
        observeQuiet();
        verify(receipts(trial, patternTools).size() == 3 && hasQueryReceipt(trial, workspaceRegexToolName, "awaiting", false),
               "the approved regex crossed its decision boundary early");
        host.capture(screenshots.filePath("agent-query-regex-approval.png"));
        recordDecision(trial, "regex-pressed");
        control<QPushButton>(host, "loomAiAllow")->click();
        until([&] { return complete() && answersWith(host, patternCode) == 1 && resultCards() == 2 &&
                           hasQueryReceipt(trial, workspaceRegexToolName, "completed", true); },
              "the approved regex did not complete with the scoped number", 65000);
        openPatternResult(host, WorkspaceQueryKind::Regex);
        expectPatternPreview(host, WorkspaceQueryKind::Regex);
        host.capture(screenshots.filePath("agent-query-regex-utf16.png"));
        return;
    }

    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    selectInstalledWorkspace(host, workspace);
    until([&] { return sessions->topLevelItemCount() == 1; }, "cold reopen did not retain the pattern query conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    until([&] { return answersWith(host, patternPath) >= 1 && answersWith(host, patternCode) == 1 && resultCards() == 2; },
          "cold reopen lost an approved pattern search result");
    openPatternResult(host, WorkspaceQueryKind::Glob);
    expectPatternPreview(host, WorkspaceQueryKind::Glob);
    openPatternResult(host, WorkspaceQueryKind::Regex);
    expectPatternPreview(host, WorkspaceQueryKind::Regex);
    QSaveFile replacement(trial.filePath("records/" + patternPath));
    const QByteArray changed = "Notebook\nSelected entry\nThe authorized file changed after search.\n";
    verify(replacement.open(QIODevice::WriteOnly) && replacement.write(changed) == changed.size() && replacement.commit(),
           "could not replace the isolated pattern fixture after reopening");
    openPatternResult(host, WorkspaceQueryKind::Regex);
    auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
    auto* status = control<QLabel>(host, "loomAiFileStatus");
    until([&] { return preview->toPlainText().isEmpty() && status->text().contains(QStringLiteral("重新搜索")); },
          "a persisted regex result opened replacement bytes");
    verify(!control<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled(), "stale match bytes were available to attach");
    host.capture(screenshots.filePath("agent-query-reopen-stale.png"));
}
