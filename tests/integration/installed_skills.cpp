#include "installed_skills.hpp"
#include "installed_chat.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTextBrowser>
#include <QToolButton>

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
