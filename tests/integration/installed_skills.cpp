#include "installed_skills.hpp"
#include "installed_chat.hpp"
#include "installed_files.hpp"
#include <loom_ai/workspace_search_skill.hpp>
#include <loom_ai/workspace_search_tool.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QTextBrowser>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>

namespace {
const auto externalLabel = QStringLiteral("测试整理 (1.0.0)");
const auto builtinLabel = QStringLiteral("结构化摘要 (1.0.0)");

QJsonObject readQuestions(const QDir& trial)
{
    QFile fixture(trial.filePath("questions.json"));
    verify(fixture.open(QIODevice::ReadOnly), "could not open synthetic skill inputs");
    return QJsonDocument::fromJson(fixture.readAll()).object();
}

void awaitAnswer(InstalledHost& host, const QString& answer)
{
    until([&] {
        return answersWith(host, answer, Qt::CaseInsensitive) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "expected skill scenario response from the local model", 45000);
}

QListWidget* typeCommand(InstalledHost& host, const QString& command)
{
    auto* editor = control<QPlainTextEdit>(host, "loomAiPrompt");
    host.chat()->window()->activateWindow();
    editor->setFocus();
    QApplication::processEvents();
    verify(editor->hasFocus(), "composer did not accept keyboard focus");
    editor->insertPlainText(command);
    return control<QListWidget>(host, "loomAiComposerMenu");
}

void captureActivation(InstalledHost& host, const QString& token, const QString& path)
{
    for (auto* step : host.chat()->findChildren<QToolButton*>("loomAiToolProcess")) {
        if (step->text() != QStringLiteral("已激活技能")) continue;
        for (auto* detail : step->parentWidget()->findChildren<QLabel*>()) {
            if (detail->text() != token) continue;
            if (!step->isChecked()) step->click();
            verify(detail->isVisible(), "activation detail did not disclose the persistent skill token");
            control<QScrollArea>(host, "loomAiTranscriptScroll")->ensureWidgetVisible(step);
            host.capture(path);
            return;
        }
    }
    throw std::runtime_error("expected skill identity missing from the rendered timeline");
}
} // namespace

void exerciseInstalledSkills(InstalledHost& host, const QString& root, const QString& evidence, bool reopen)
{
    const QDir trial(root);
    const auto questions = readQuestions(trial);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return presets->findText(externalLabel) >= 0 && presets->findText(builtinLabel) >= 0; },
          "trusted external and builtin Wuwe skills were not published");
    const auto external = presets->itemData(presets->findText(externalLabel)).toString();
    const auto builtin = presets->itemData(presets->findText(builtinLabel)).toString();
    const QJsonObject identities{{"external", external}, {"builtin", builtin}};
    QFile saved(trial.filePath("identities.json"));
    if (!reopen) {
        verify(saved.open(QIODevice::WriteOnly) && saved.write(QJsonDocument(identities).toJson()) > 0 && saved.flush(),
               "could not record the advertised skill identities");
        saved.close();
        chooseMaterial(host, trial.filePath("history.md"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        submit(host, questions["seed"].toString());
        awaitAnswer(host, "amber");
        chooseMaterial(host, trial.filePath("draft.md"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        auto* editor = control<QPlainTextEdit>(host, "loomAiPrompt");
        const auto question = questions["external"].toString();
        editor->setPlainText(question + " ");
        editor->moveCursor(QTextCursor::End);
        auto* menu = typeCommand(host, "/test.notes");
        verify(menu->isVisible() && menu->count() == 1 && menu->item(0)->data(Qt::UserRole) == external,
               "slash command did not offer the exact external skill");
        host.capture(QDir(evidence).filePath("skills-command.png"));
        QKeyEvent accept(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &accept);
        auto* scope = control<QLabel>(host, "loomAiSkillScope");
        verify(menu->isHidden() && editor->toPlainText() == question + " " && presets->currentData() == external &&
               control<QComboBox>(host, "loomAiMode")->currentData().toBool() && scope->isVisible() &&
               scope->text().contains(externalLabel) && scope->text().contains(QStringLiteral("仅发送本轮输入的文字")) &&
               scope->toolTip() == external && control<QLabel>(host, "loomAiMaterial")->text().contains("draft.md") &&
               control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isHidden(),
               "skill selection lost its identity, sending scope or unsent text and material");
        host.capture(QDir(evidence).filePath("skills-selected.png"));
        control<QPushButton>(host, "loomAiSend")->click();
        awaitAnswer(host, "Iriswheel");
        captureActivation(host, external, QDir(evidence).filePath("skills-external.png"));
        return;
    }
    verify(saved.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(saved.readAll()).object() == identities,
           "cold host published different tokens for unmodified skills");
    awaitAnswer(host, "Iriswheel");
    control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
    until([&] { return presets->currentData() == external && control<QLabel>(host, "loomAiSkillScope")->toolTip() == external; },
          "cold host did not restore the selected exact skill");
    captureActivation(host, external, QDir(evidence).filePath("skills-reopened.png"));

    host.configureEntry("loom.ai.agent", {});
    until([&] {
        auto* choices = control<QComboBox>(host, "loomAiAgentPreset");
        const int old = choices->findData(external);
        return choices->findData(builtin) >= 0 && (old < 0 || !choices->itemData(old, Qt::UserRole + 1).toBool());
    }, "removing the trusted directory did not withdraw the external skill");
    auto* menu = typeCommand(host, "/");
    bool builtinCommand = false;
    for (int index = 0; index < menu->count(); ++index) {
        const auto command = menu->item(index)->data(Qt::UserRole).toString();
        verify(command != external, "removed skill remained in the slash menu");
        if (command == builtin) builtinCommand = true;
    }
    verify(menu->isVisible() && builtinCommand, "builtin skill disappeared with the configured directory");
    control<QPlainTextEdit>(host, "loomAiPrompt")->clear();
    control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
    presets = control<QComboBox>(host, "loomAiAgentPreset");
    presets->setCurrentIndex(presets->findData(builtin));
    verify(QMetaObject::invokeMethod(presets, "activated", Q_ARG(int, presets->currentIndex())),
           "could not activate the installed builtin skill");
    submit(host, questions["builtin"].toString(), true);
    awaitAnswer(host, "648291");
    captureActivation(host, builtin, QDir(evidence).filePath("skills-builtin.png"));
    auto* preview = reportForAnswer(host, "648291");
    verify(preview, "builtin summary is missing its Markdown report");
    preview->click();
    auto* dialog = control<QDialog>(host, "loomAiReportPreview");
    auto* body = dialog->findChild<QTextBrowser*>();
    verify(dialog->isVisible() && body && body->toPlainText().contains("648291") &&
           body->toPlainText().contains(QStringLiteral("松林")) && body->toPlainText().contains(QStringLiteral("林青")) &&
           dialog->grab().save(QDir(evidence).filePath("skills-summary-report.png")), "builtin report was not visible");
    dialog->reject();
    submit(host, questions["direct"].toString());
    verify(control<QLabel>(host, "loomAiSkillScope")->isHidden(), "direct question retained a skill scope");
    control<QPushButton>(host, "loomAiOmitHistory")->click();
    awaitAnswer(host, "27");
}

void checkStandaloneSkillRouting(InstalledHost& host, const QString& root)
{
    verify(control<QComboBox>(host, "loomAiAgentPreset")->findData("skill-routing") < 0,
           "standalone LLM advertised automatic skill selection");
    const QDir trial(root);
    chooseMaterial(host, trial.filePath("previous.md"));
    control<QCheckBox>(host,"loomAiAllowMaterialUpload")->click();
    submit(host, readQuestions(trial)["seed"].toString());
    awaitAnswer(host, "apricot");
}

void exerciseInstalledSkillRouting(InstalledHost& host, const QString& root, const QString& evidence, bool reopen)
{
    const QDir trial(root);
    const auto questions = readQuestions(trial);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return presets->findData("skill-routing") >= 0; }, "Agent did not advertise automatic skill selection");
    const auto index = presets->findData("skill:test.postmark@2.0.0#", Qt::UserRole, Qt::MatchStartsWith);
    verify(index >= 0 && presets->findData("skill:test.postmark@1.0.0#", Qt::UserRole, Qt::MatchStartsWith) >= 0,
           "both installed versions of the synthetic skill must be available");
    const auto token = presets->itemData(index).toString();
    QFile identity(trial.filePath("routing-token.txt"));
    if (reopen) {
        verify(identity.open(QIODevice::ReadOnly) && identity.readAll() == token.toUtf8(), "cold activation token changed");
        awaitAnswer(host, "Brindlewick");
        awaitAnswer(host, "56");
        captureActivation(host, token, QDir(evidence).filePath("skill-routing-reopened.png"));
        QStringList labels;
        for (const auto* row : host.chat()->findChildren<QToolButton*>("loomAiToolProcess")) labels.append(row->text());
        verify(labels.count(QStringLiteral("模型已选择技能")) == 1 && labels.count(QStringLiteral("已激活技能")) == 1 &&
               labels.count(QStringLiteral("模型直接作答")) == 1, "cold timeline did not distinguish routing choices and activation");
        return;
    }
    verify(identity.open(QIODevice::WriteOnly) && identity.write(token.toUtf8()) == token.size() && identity.flush(),
           "could not record independently advertised exact skill identity");
    identity.close();
    chooseMaterial(host, trial.filePath("draft.md"));
    control<QCheckBox>(host,"loomAiAllowMaterialUpload")->click();
    control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
    presets->setCurrentIndex(presets->findData("skill-routing"));
    verify(QMetaObject::invokeMethod(presets, "activated", Q_ARG(int, presets->currentIndex())), "could not activate skill routing");
    auto* scope = control<QLabel>(host, "loomAiSkillScope");
    verify(scope->isVisible() && scope->text().contains(QStringLiteral("本轮")) &&
           scope->text().contains(QStringLiteral("可直接回答")) && scope->toolTip().contains("test.postmark@1.0.0") &&
           scope->toolTip().contains("test.postmark@2.0.0") && control<QLabel>(host, "loomAiMaterial")->text().contains("draft.md") &&
           !control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isVisible(), "composer lacks the current routing scope");
    host.capture(QDir(evidence).filePath("skill-routing-scope.png"));
    submit(host, questions["activate"].toString(), true);
    awaitAnswer(host, "Brindlewick");
    captureActivation(host, token, QDir(evidence).filePath("skill-routing-selected.png"));
    submit(host, questions["ordinary"].toString(), true);
    awaitAnswer(host, "56");
    submit(host, questions["invalid"].toString(), true);
    until([&] {
        return control<QPushButton>(host, "loomAiStop")->isHidden() &&
               !host.chat()->findChildren<QPushButton*>("loomAiRetry").isEmpty();
    }, "invalid multi-call decision did not fail the active Run");
}

namespace {
using namespace loom_ai::ports;
const auto searchSkillWorkspace = QStringLiteral("Workspace review verification");
const auto searchSkillQuery = QStringLiteral("LoomWorkspaceSkillNeedle");
const auto searchSkillCode = QStringLiteral("74395612");
const auto fallbackPrompt = QStringLiteral("Reply with exactly 49.");

void checkSearchSkillWire(const QDir& trial)
{
    verify(!QFile::exists(trial.filePath("workspace-search-skill-wire-error")),
           "workspace search skill wire audit rejected the traffic");
}

QString availableWorkspaceSearchSkill(InstalledHost& host)
{
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    for (int index = 0; index < presets->count(); ++index) {
        const auto token = presets->itemData(index).toString();
        if (presets->itemData(index, Qt::UserRole + 1).toBool() && isWorkspaceSearchSkillPreset(token)) return token;
    }
    return {};
}

void markSearchSkill(const QDir& trial, const QString& file, const QString& text)
{
    QSaveFile marker(trial.filePath(file));
    const auto bytes = text.toUtf8();
    verify(marker.open(QIODevice::WriteOnly) && marker.write(bytes) == bytes.size() && marker.commit(),
           "could not record the installed skill decision for wire verification");
}

bool disclosedNorthScope(QWidget& widget, bool query)
{
    const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    const auto labels = widget.findChildren<QLabel*>();
    return !endpoint.isEmpty() && std::any_of(labels.cbegin(), labels.cend(), [&](auto* label) {
        return label->text().contains("north") && label->text().contains(model) && label->text().contains(endpoint) &&
               (!query || label->text().contains(searchSkillQuery));
    });
}

QJsonObject pendingSearch(const QDir& trial)
{
    const QDir journal(trial.filePath("journal"));
    for (const auto& name : journal.entryList({"*.json"}, QDir::Files)) {
        QFile file(journal.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto receipt = QJsonDocument::fromJson(file.readAll()).object();
        if (receipt.value("name") == QString::fromLatin1(workspaceSearchToolName) && receipt.value("status") == "awaiting")
            return receipt;
    }
    return {};
}

void verifySkillSearchResult(InstalledHost& host, bool truncated)
{
    until([&] { return host.chat()->findChild<QPushButton*>("loomAiOpenWorkspaceSearchResults") != nullptr; },
          "the completed skill did not expose its saved search record");
    auto* results = control<QPushButton>(host, "loomAiOpenWorkspaceSearchResults");
    verify(results->isVisible() && results->isEnabled(), "the skill search result could not be opened");
    results->click();
    until([&] { return host.chat()->findChild<QListWidget*>("loomAiWorkspaceSearchResultRows") != nullptr; },
          "the skill search record could not reopen its result list");
    auto* hits = control<QListWidget>(host, "loomAiWorkspaceSearchResultRows");
    const int count = truncated ? 20 : 1;
    verify(hits->isVisible() && hits->count() == count, "the skill report did not retain its compact list size");
    for (int row = 0; row < count; ++row)
        verify(hits->item(row)->text() == QStringLiteral("north/entry.md · 第 %1 行").arg(row + 3),
               "the skill report lost an approved match or displayed an out-of-scope hit");
    if (truncated) {
        auto* dialog = control<QDialog>(host, "loomAiWorkspaceSearchResults");
        const auto labels = dialog->findChildren<QLabel*>();
        verify(std::any_of(labels.cbegin(), labels.cend(), [](auto* label) { return label->text().contains(QStringLiteral("部分结果")); }) &&
               !dialog->findChild<QPlainTextEdit*>("loomAiWorkspaceSearchResultExcerpt"),
               "a truncated skill report did not remain a compact result without an artifact");
    }
    hits->setCurrentRow(0);
    control<QPushButton>(host, "loomAiOpenWorkspaceSearchMatch")->click();
    until([&] { return control<QPlainTextEdit>(host, "loomAiFilePreview")->toPlainText().contains(searchSkillCode); },
          "the skill's verified search hit did not open the original file and line");
}

void verifySkillHistoryDisclosure(InstalledHost& host, const QDir& trial)
{
    const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
    const auto originalModel = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    const auto replacement = QStringLiteral("review-skill-history-disclosure-test-model");
    const auto prompt = QStringLiteral("Review the previous answer after changing only the model.");
    auto* material = control<QPushButton>(host, "loomAiRemoveMaterial");
    if (material->isVisible()) material->click();
    control<QPushButton>(host, "loomAiModel")->click();
    auto* settings = control<QDialog>(host, "loomAiModelSettings");
    auto* address = control<QLineEdit>(host, "loomAiEndpoint");
    auto* model = control<QLineEdit>(host, "loomAiModelId");
    verify(settings->isVisible() && address->text() == endpoint && model->text() == originalModel && replacement != originalModel,
          "history disclosure trial did not start with the recorded model and endpoint");
    model->setText(replacement);
    verify(address->text() == endpoint, "changing the model also changed the endpoint");
    control<QDialogButtonBox>(host, "loomAiModelActions")->button(QDialogButtonBox::Save)->click();
    submit(host, prompt);
    QDialog* dialog = nullptr;
    until([&] {
        checkSearchSkillWire(trial);
        dialog = host.chat()->findChild<QDialog*>("loomAiHistoryConsent");
        return dialog && dialog->isVisible();
    }, "changing only the model did not disclose the prior workspace skill text");
    const auto labels = dialog->findChildren<QLabel*>();
    verify(std::any_of(labels.cbegin(), labels.cend(), [&](auto* label) {
        return label->text().contains(replacement) && label->text().contains(endpoint) &&
               label->text().contains(QStringLiteral("以前已完成的问答文字"));
    }), "the historical disclosure did not identify the changed model and the original endpoint");
    dialog->reject();
    until([&] {
        checkSearchSkillWire(trial);
        return control<QPlainTextEdit>(host, "loomAiPrompt")->toPlainText() == prompt &&
               control<QPushButton>(host, "loomAiSend")->isEnabled() && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "dismissing historical disclosure did not restore the unsent direct question");
}
}

void seedInstalledWorkspaceSearchSkill(InstalledHost& host, const QString& trial)
{
    const QDir input(trial);
    createInstalledWorkspace(host, searchSkillWorkspace);
    if (!QFile::exists(input.filePath("clean-history-profile"))) {
        chooseMaterial(host, input.filePath("history.md"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->setChecked(true);
    }
    submit(host, readQuestions(input).value("seed").toString());
    until([&] {
        checkSearchSkillWire(input);
        return answersWith(host, "amber", Qt::CaseInsensitive) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the isolated direct turn did not establish private history before selecting the skill", 45000);
}

void checkUnavailableWorkspaceSearchSkill(InstalledHost& host, bool checkDirectAnswer)
{
    verify(availableWorkspaceSearchSkill(host).isEmpty(), "the workspace review skill was advertised without all dependencies");
    auto* editor = control<QPlainTextEdit>(host, "loomAiPrompt");
    editor->clear();
    auto* menu = typeCommand(host, "/loom.workspace-search-review");
    for (int i = 0; i < menu->count(); ++i) {
        verify(!isWorkspaceSearchSkillPreset(menu->item(i)->data(Qt::UserRole).toString()),
               "the unavailable workspace review skill appeared in the slash menu");
    }
    editor->clear();
    if (checkDirectAnswer) {
        submit(host, fallbackPrompt);
        awaitAnswer(host, "49");
    }
}

void exerciseInstalledWorkspaceSearchSkill(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    const QDir input(trial);
    const QDir output(evidence);
    const bool inspect = phase == "workspace-search-skill-inspect";
    const bool deny = phase == "workspace-search-skill-deny";
    const bool truncated = QFile::exists(input.filePath("truncated-profile"));
    const auto wireHealthy = [&] { checkSearchSkillWire(input); };
    selectInstalledWorkspace(host, searchSkillWorkspace);
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "the review skill lost its workspace conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    openInstalledFilePanel(host);
    if (!inspect) {
        chooseInstalledWorkspaceRoot(host, input.filePath("records"));
    }
    selectInstalledFile(host, "north");
    until([&] { return !availableWorkspaceSearchSkill(host).isEmpty(); }, "the compatible packages did not offer the workspace review skill");
    const auto token = availableWorkspaceSearchSkill(host);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    auto* mode = control<QComboBox>(host, "loomAiMode");
    auto* skillScope = control<QLabel>(host, "loomAiSkillScope");
    if (inspect) {
        QFile saved(input.filePath("skill-token.txt"));
        verify(saved.open(QIODevice::ReadOnly) && QString::fromUtf8(saved.readAll()) == token,
               "cold open changed the exact published skill identity");
        awaitAnswer(host, searchSkillCode);
        mode->setCurrentIndex(1);
        until([&] { return presets->currentData() == token && skillScope->toolTip() == token; },
              "cold open did not restore the selected workspace review skill");
        captureActivation(host, token, output.filePath(truncated ? "skill-search-truncated-cold.png" : "skill-search-cold.png"));
        verifySkillSearchResult(host, truncated);
        if (QFile::exists(input.filePath("clean-history-profile"))) verifySkillHistoryDisclosure(host, input);
        return;
    }

    markSearchSkill(input, "skill-token.txt", token);
    chooseMaterial(host, input.filePath("draft.md"));
    control<QCheckBox>(host, "loomAiAllowMaterialUpload")->setChecked(true);
    const int routing = presets->findData("skill-routing");
    if (routing >= 0) {
        mode->setCurrentIndex(1);
        presets->setCurrentIndex(routing);
        verify(QMetaObject::invokeMethod(presets, "activated", Q_ARG(int, routing)), "could not inspect the routing scope");
        verify(!skillScope->toolTip().contains(QString::fromLatin1(workspaceSearchSkillId)),
               "the explicit workspace review skill leaked into automatic routing");
    }

    const auto question = readQuestions(input).value("skill").toString();
    auto* editor = control<QPlainTextEdit>(host, "loomAiPrompt");
    editor->setPlainText(question + ' ');
    editor->moveCursor(QTextCursor::End);
    auto* menu = typeCommand(host, "/loom.workspace-search-review");
    verify(menu->isVisible() && menu->count() == 1 && menu->item(0)->data(Qt::UserRole) == token,
           "the manual slash command did not select the exact workspace review skill");
    QKeyEvent accept(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(editor, &accept);
    verify(menu->isHidden() && presets->currentData() == token && mode->currentData().toBool() &&
           skillScope->isVisible() && skillScope->toolTip() == token && editor->toPlainText().trimmed() == question &&
           control<QLabel>(host, "loomAiMaterial")->text().contains("draft.md") &&
           control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isHidden() &&
           control<QCheckBox>(host, "loomAiReviewThisTurn")->isHidden(),
           "workspace review lost its selected identity, unsent draft, or text-only input boundary");
    auto* scope = control<QComboBox>(host, "loomAiWorkspaceSearchScope");
    until([&] { return scope->isVisible() && scope->isEnabled() && scope->itemText(1).contains("north"); },
          "the review skill did not expose the north folder selection");
    scope->setCurrentIndex(1);
    auto* send = control<QPushButton>(host, "loomAiSend");
    const auto disclosure = [&] {
        until([&] { wireHealthy(); return send->isEnabled(); }, "could not submit the review skill's scoped prompt");
        send->click();
        auto* dialog = control<QDialog>(host, "loomAiWorkspaceSearchConsent");
        verify(dialog->isVisible() && disclosedNorthScope(*dialog, false),
               "workspace review did not disclose the exact north directory and model route");
        return dialog;
    };
    disclosure()->reject();
    verify(editor->toPlainText().trimmed() == question, "cancelling the disclosure lost the unsent text");
    disclosure();
    if (!deny && !truncated) host.capture(output.filePath("skill-search-consent.png"));
    markSearchSkill(input, "scope-confirmed", token);
    control<QPushButton>(host, "loomAiConfirmWorkspaceSearch")->click();

    auto* approval = control<QFrame>(host, "loomAiApproval");
    QJsonObject pending;
    until([&] {
        wireHealthy();
        if (!approval->isVisible()) return false;
        pending = pendingSearch(input);
        return !pending.isEmpty();
    }, "the review skill did not reach a Harness-backed literal approval", 75000);
    verify(disclosedNorthScope(*approval, true) && !pending.value("harnessApproved").toBool() &&
           !pending.value("ownerCheckout").toBool() && !pending.contains("resultSha256"),
           "the workspace review crossed the approval boundary or changed its query or directory");
    if (deny) {
        control<QPushButton>(host, "loomAiDeny")->click();
        until([&] {
            wireHealthy();
            return approval->isHidden() && control<QPushButton>(host, "loomAiStop")->isHidden();
        }, "the denied review search did not clear its approval and settle");
        verify(host.chat()->findChildren<QPushButton*>("loomAiOpenWorkspaceSearchResults").isEmpty(),
               "denying the review search published a result card");
        return;
    }

    selectInstalledFile(host, "south");
    verify(disclosedNorthScope(*approval, true), "browsing south changed the previously disclosed north scope");
    const auto wireCall = pending.value("wireCallId").toString();
    verify(!wireCall.isEmpty(), "the skill approval was not bound to its original model call");
    if (!truncated) host.capture(output.filePath("skill-search-approval.png"));
    markSearchSkill(input, "allow-pressed", wireCall);
    control<QPushButton>(host, "loomAiAllow")->click();
    until([&] {
        wireHealthy();
        return answersWith(host, searchSkillCode) == 1 && approval->isHidden() && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the review skill did not publish its approved north result", 75000);
    captureActivation(host, token, output.filePath(truncated ? "skill-search-truncated-activated.png" : "skill-search-activated.png"));
    verifySkillSearchResult(host, truncated);
    host.capture(output.filePath(truncated ? "skill-search-truncated-result.png" : "skill-search-result.png"));
}
