#include "installed_chat.hpp"
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
#include "installed_agent_context.hpp"
#endif
#include "installed_auto_compaction.hpp"
#include "installed_auto_title.hpp"
#include "installed_indexed_history.hpp"
#include "installed_session_catalog.hpp"
#include "installed_session_order.hpp"
#include "installed_report_pdf.hpp"
#include "installed_diagnostic_codes.hpp"
#include "installed_plan_review.hpp"
#include "installed_user_question.hpp"
#include "installed_workflow_template.hpp"
#include "installed_team_text.hpp"
#include "installed_skills.hpp"
#include "installed_reminders.hpp"
#include "installed_files.hpp"
#include "installed_workspace_query.hpp"
#include "installed_goals.hpp"
#include "installed_images.hpp"
#include "installed_workspace_search.hpp"
#include "installed_read.hpp"

#include <loom_ai/agent_presets.hpp>
#include <loom_ai/goal_control.hpp>
#include <loom_ai/goal_workspace_search.hpp>
#include <loom_ai/ports.hpp>
#include <loom_ai/workspace_search_skill.hpp>
#include <loom_ai/workspace_read_tool.hpp>
#include <loom_ai/workspace_search_artifact.hpp>
#include <QApplication>
#include <QAbstractItemModel>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QMenu>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLibrary>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QToolButton>
#include <QVersionNumber>
#include <algorithm>
#include <iostream>

namespace ports = loom_ai::ports;

namespace {
const auto llm = QStringLiteral("org.loom.ai.llm");
const auto agent = QStringLiteral("org.loom.ai.agent");
const auto harness = QStringLiteral("org.loom.ai.harness");
const auto materials = QStringLiteral("org.loom.ai.tool.materials");
const auto marker = QStringLiteral("LOOM_AI_APPROVED_SOURCE_2026");
const auto direct = QStringLiteral("LOOM_LLM_ONLY_FIRST_TURN");
const auto follow = QStringLiteral("LOOM_LLM_ONLY_FOLLOW_UP");
const auto summaryFirst = QStringLiteral("sequoia");
const auto summaryRecent = QStringLiteral("violet");

struct Inputs {
    QString runtime, llmPackage, agentPackage, harnessPackage, materialPackage, evidence;
};

bool modeAvailable(const InstalledHost& host)
{
    return control<QComboBox>(host, "loomAiMode")->isEnabled();
}

void expectPendingApproval(InstalledHost& host, int timeoutMs = 10000)
{
    until([&] { return !control<QFrame>(host, "loomAiApproval")->isHidden(); },
        "the selected model never requested real Harness approval", timeoutMs);
}

void install(InstalledHost& host, const QString& package, const QString& moduleId)
{
    const auto digest = host.install(package, moduleId);
    std::cout << moduleId.toStdString() << ' ' << digest.toStdString() << '\n';
}

void waitForDirectOnly(InstalledHost& host)
{
    until([&] { return !host.published<ports::AgentPort>(ports::agentKey) && !modeAvailable(host); },
        "agent availability remained visible after a required plugin was absent");
    verify(control<QComboBox>(host, "loomAiMode")->currentIndex() == 0, "composer did not fall back to direct Q&A");
}

void waitForAgentWithoutHarness(InstalledHost& host)
{
    const auto llmVersion = QVersionNumber::fromString(host.installed(llm).version);
    const auto agentVersion = QVersionNumber::fromString(host.installed(agent).version);
    if (llmVersion < QVersionNumber(0, 41, 0) || agentVersion < QVersionNumber(0, 11, 0)) {
        waitForDirectOnly(host);
        return;
    }
    auto* mode = control<QComboBox>(host, "loomAiMode");
    until([&] { return !host.published<ports::AgentPort>(ports::agentKey) && mode->isEnabled(); },
          "removing Harness did not retain the independent conversational presets");
    mode->setCurrentIndex(1);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    QStringList independent{QStringLiteral("plan-review")};
    if (llmVersion >= QVersionNumber(0, 42, 0) && agentVersion >= QVersionNumber(0, 12, 0))
        independent.append(QStringLiteral("user-question"));
    if (llmVersion >= QVersionNumber(0, 45, 0) && agentVersion >= QVersionNumber(0, 16, 0))
        independent.append(QStringLiteral("team-text"));
    independent.sort();
    until([&] {
        QStringList enabled;
        for (int i = 0; i < presets->count(); ++i)
            if (presets->itemData(i, Qt::UserRole + 1).toBool()) enabled.append(presets->itemData(i).toString());
        enabled.sort();
        return presets->isVisible() && enabled == independent;
    }, "the independent conversational presets did not match the installed Agent and LLM versions");
    mode->setCurrentIndex(0);
}

QString prepareHistory(const QDir& trial, const QString& provider = QStringLiteral("replay"))
{
    verify(trial.mkpath(QStringLiteral("history")), "cannot create isolated history directory");
    const auto history = trial.absoluteFilePath(QStringLiteral("history"));
    QSettings models(QDir(history).absoluteFilePath(QStringLiteral("models.ini")), QSettings::IniFormat);
    models.setValue(QStringLiteral("provider"), provider);
    if (provider == QStringLiteral("vllm")) {
        const auto endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT");
        const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL");
        if (!endpoint.isEmpty()) models.setValue(QStringLiteral("endpoint"), endpoint);
        if (!model.isEmpty()) models.setValue(QStringLiteral("model"), model);
    }
    models.sync();
    verify(models.status() == QSettings::NoError, "could not set the isolated model provider");
    return history;
}

QString writeFixtureFile(const QDir& trial, const QString& name, const QByteArray& contents)
{
    const auto path = trial.absoluteFilePath(name);
    QFile material(path);
    verify(material.open(QIODevice::WriteOnly) && material.write(contents) == contents.size() && material.flush(),
        "cannot write the isolated test fixture");
    return path;
}

QString defaultHistoryTestWorkspace(const QString& root, const QString& phase)
{
    return QDir(root).filePath(phase.endsWith("-second") ? "second-workspace" : "first-workspace");
}

void exerciseDefaultHistory(const Inputs& input, const QString& root, const QString& phase)
{
    const QDir trial(root);
    const bool second = phase.endsWith("-second");
    const bool explicitDirectory = phase.endsWith("-explicit");
    const bool reopening = phase.startsWith("default-history-reopen-");
    const auto firstQuestion = QStringLiteral("DEFAULT_HISTORY_FIRST_WORKSPACE");
    const auto secondQuestion = QStringLiteral("DEFAULT_HISTORY_SECOND_WORKSPACE");
    const auto explicitQuestion = QStringLiteral("CONFIGURED_HISTORY_TAKES_PRIORITY");
    const auto question = explicitDirectory ? explicitQuestion : second ? secondQuestion : firstQuestion;
    InstalledHost host(input.runtime, defaultHistoryTestWorkspace(root, phase));
    if (phase.startsWith("default-history-seed-")) install(host, input.llmPackage, llm);
    if (phase == "default-history-set-explicit")
        host.configureHistory(prepareHistory(QDir(trial.filePath("explicit-store"))));
    host.showChat();
    waitForDirectOnly(host);
    auto* prompt = control<QPlainTextEdit>(host, "loomAiPrompt");
    until([&] { return prompt->isEnabled(); },
          "opening standalone chat did not enable input without selecting a history directory");
    verify(host.chat()->findChildren<QFileDialog*>().isEmpty(), "opening chat displayed a history file-picker");
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    if (!reopening) {
        verify(sessions->topLevelItemCount() == 0, "a new history location inherited sessions from another workspace");
        auto* modelButton = control<QPushButton>(host, "loomAiModel");
        modelButton->click();
        auto* provider = control<QComboBox>(host, "loomAiProvider");
        const auto replay = provider->findData(QStringLiteral("replay"));
        verify(replay >= 0, "the standalone model settings did not offer offline replay");
        provider->setCurrentIndex(replay);
        auto* settings = control<QDialogButtonBox>(host, "loomAiModelActions");
        settings->button(QDialogButtonBox::Save)->click();
        until([&] { return modelButton->text().contains(QStringLiteral("离线重放")); }, "the selected replay model was not applied");
        prompt->setPlainText(question);
        auto* send = control<QPushButton>(host, "loomAiSend");
        until([&] { return send->isEnabled(); }, "entering a prompt did not enable Send after default history startup");
        send->click();
    } else {
        until([&] { return sessions->topLevelItemCount() == 1; }, "cold standalone chat did not restore its single session");
        sessions->setCurrentItem(sessions->topLevelItem(0));
        verify(control<QPushButton>(host, "loomAiModel")->text().contains(QStringLiteral("离线重放")),
               "cold standalone chat lost the model selection from its history directory");
    }
    until([&] { return sessions->topLevelItemCount() == 1 && answersWith(host, question) == 1 &&
        control<QPushButton>(host, "loomAiStop")->isHidden(); }, "standalone chat did not save or restore the replay answer");
    for (const auto& other : {firstQuestion, secondQuestion, explicitQuestion}) {
        if (other != question) verify(answersWith(host, other) == 0, "another history location's answer leaked into this workspace");
    }
    if (explicitDirectory)
        verify(QFileInfo(trial.filePath("explicit-store/history/history.sqlite3")).isFile(), "explicit history did not create its own SQLite database");
    if (!second && !explicitDirectory)
        host.capture(QDir(input.evidence).filePath(reopening ? "default-history-reopened.png" : "default-history-first-answer.png"));
    host.close();
}

QStringList defaultHistoryDatabases()
{
    QStringList found;
    QDirIterator files(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation),
        {QStringLiteral("history.sqlite3")}, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (files.hasNext()) found.append(files.next());
    found.sort();
    return found;
}

void exerciseForward(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    const auto history = prepareHistory(trial);
    const auto material = writeFixtureFile(trial, QStringLiteral("review.md"), marker.toUtf8());

    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    until([&] { return control<QPushButton>(host, "loomAiOpenHistory")->isHidden(); },
        "configured history did not open");
    waitForDirectOnly(host);
    submit(host, direct);
    until([&] { return answersWith(host, direct) == 1; }, "LLM-only route did not complete a replay response");
    host.publishIncompatibleAgent();
    waitForDirectOnly(host);
    submit(host, follow);
    until([&] { return answersWith(host, follow) == 1; }, "LLM-only conversation lost its follow-up");

    install(host, input.agentPackage, agent);
    waitForAgentWithoutHarness(host);
    install(host, input.harnessPackage, harness);
    until([&] { return host.published<ports::AgentPort>(ports::agentKey) && modeAvailable(host); },
          "compatible Agent and Harness never enabled ordinary Agent mode");
    control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] {
        const int materials = presets->findData(QStringLiteral("materials"));
        return materials >= 0 && presets->itemData(materials, Qt::UserRole + 1).toBool();
    }, "the ordinary material analysis preset did not load with Harness");
    presets->setCurrentIndex(presets->findData(QStringLiteral("materials")));
    install(host, input.materialPackage, materials);
    until([&] { return host.published<ports::MaterialToolPort>(ports::materialsKey); },
        "material plugin did not publish its installed service");
    chooseMaterial(host, material);
    submit(host, QStringLiteral("Read the selected material."), true);
    expectPendingApproval(host);
    verify(answersWith(host, marker) == 0, "material appeared in a model response before approval");
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("approval.png")));
    control<QPushButton>(host, "loomAiAllow")->click();
    until([&] { return answersWith(host, marker) == 1; }, "approved material response did not reach the public history");
    verify(!host.chat()->findChildren<QToolButton*>(QStringLiteral("loomAiToolProcess")).isEmpty(),
        "public tool activity was not rendered");
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("conversation.png")));

    chooseMaterial(host, material);
    submit(host, QStringLiteral("Begin another read."), true);
    expectPendingApproval(host);
    host.setEnabled(harness, false);
    until([&] {
        return control<QFrame>(host, "loomAiApproval")->isHidden()
            && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "retiring Harness retained an in-flight approval or turn");
    waitForAgentWithoutHarness(host);
    verify(answersWith(host, marker) == 1, "retired Harness dispatched the unapproved read");
    host.setEnabled(harness, true);
    until([&] { return host.published<ports::AgentPort>(ports::agentKey) && modeAvailable(host); },
          "reactivating Harness did not re-enable ordinary Agent mode");
    host.setEnabled(agent, false);
    waitForDirectOnly(host);
    verify(host.published<ports::HarnessPort>(ports::harnessKey), "Harness vanished with Agent");
    host.remove(agent);
    host.remove(harness);
    host.remove(materials);
    waitForDirectOnly(host);
    host.close();
}

void exerciseReopen(const Inputs& input, const QString& root)
{
    InstalledHost host(input.runtime, QDir(root).absoluteFilePath(QStringLiteral("workspace")));
    host.showChat();
    waitForDirectOnly(host);
    until([&] {
        return answersWith(host, direct) == 1 && answersWith(host, follow) == 1 && answersWith(host, marker) == 1;
    }, "cold LLM-only reopen did not restore committed replies and the approved material result");
    verify(!host.chat()->findChildren<QToolButton*>(QStringLiteral("loomAiToolProcess")).isEmpty(),
        "cold LLM-only reopen lost committed tool history");
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("reopened-llm-only.png")));
    host.setEnabled(llm, false);
    until([&] { return !host.chat() && !host.published<ports::ModelPort>(ports::modelKey); },
        "stopping LLM did not withdraw its model and UI registrations");
    host.close();
}

void exerciseUpgrade(const Inputs& input, const QString& root, const QString& phase)
{
    const QDir trial(root);
    InstalledHost host(input.runtime, trial.filePath("workspace"));
    if (phase == "upgrade-seed") {
        install(host, input.materialPackage, materials);
        install(host, input.harnessPackage, harness);
        install(host, input.agentPackage, agent);
        install(host, input.llmPackage, llm);
        host.configureHistory(prepareHistory(trial));
        host.showChat();
        until([&] { return modeAvailable(host); }, "previous Agent did not activate");
        submit(host, direct);
        until([&] { return answersWith(host, direct) == 1; }, "previous LLM did not save its answer");
        chooseMaterial(host, writeFixtureFile(trial, "upgrade.md", marker.toUtf8()));
        submit(host, "Read the selected material.", true);
        expectPendingApproval(host);
        control<QPushButton>(host, "loomAiAllow")->click();
        until([&] { return answersWith(host, marker) == 1; }, "previous tool result was not saved");
    } else if (phase == "upgrade-install") {
        // Each replacement is reviewed and installed into the existing extension catalog.
        const auto replace = [&](const QString& file, const QString& id) {
            const auto previous = host.installed(id);
            const auto digest = host.install(file, id);
            const auto current = host.installed(id);
            verify(digest != previous.packageHash && QVersionNumber::fromString(current.version) >
                QVersionNumber::fromString(previous.version), "replacement did not advance its release identity");
            std::cout << id.toStdString() << ' ' << previous.version.toStdString() << " -> "
                      << current.version.toStdString() << ' ' << digest.toStdString() << '\n';
        };
        replace(input.harnessPackage, harness);
        replace(input.agentPackage, agent);
        replace(input.llmPackage, llm);
    } else {
        host.showChat();
        until([&] { return modeAvailable(host) && answersWith(host, direct) == 1 &&
            answersWith(host, marker) == 1; }, "upgrade lost history or the active Agent");
        chooseMaterial(host, writeFixtureFile(trial, "after-upgrade.md", follow.toUtf8()));
        submit(host, "Read the selected material again.", true);
        expectPendingApproval(host);
        control<QPushButton>(host, "loomAiAllow")->click();
        until([&] { return answersWith(host, follow) == 1; }, "upgraded Wuwe and Harness could not complete a new read");
    }
    host.close();
}

void exerciseReverse(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    const auto history = prepareHistory(trial);
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    install(host, input.materialPackage, materials);
    install(host, input.harnessPackage, harness);
    install(host, input.agentPackage, agent);
    verify(host.published<ports::HarnessPort>(ports::harnessKey)
        && !host.published<ports::ModelPort>(ports::modelKey) && !host.published<ports::AgentPort>(ports::agentKey),
        "independent services did not wait for the model dependency");
    install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    until([&] { return modeAvailable(host); }, "reverse installation order did not assemble the service graph");
    submit(host, QStringLiteral("LOOM_AGENT_REVERSE_ORDER"), true);
    until([&] { return answersWith(host, QStringLiteral("LOOM_AGENT_REVERSE_ORDER")) == 1; },
        "Agent did not complete a replay response after reverse installation");
    host.close();
}

void exerciseLive(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    const auto history = prepareHistory(trial, QStringLiteral("vllm"));
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    waitForDirectOnly(host);
    submit(host, QStringLiteral("Reply with the single English word quartz."));
    until([&] {
        return control<QPushButton>(host, "loomAiStop")->isHidden()
            && answersWith(host, QStringLiteral("quartz")) == 1;
    }, "the isolated installed LLM did not receive the expected local vLLM response", 45000);
    verify(!control<QPushButton>(host, "loomAiDeliverables")->isVisible(),
           "ordinary direct chat showed a conversation deliverables catalog");
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-llm-only.png")));
    host.close();
}

void exerciseImages(const Inputs& input, const QString& root, bool reopen)
{
    const QDir trial(root);
    const auto history = reopen ? trial.filePath(QStringLiteral("history")) : prepareHistory(trial, QStringLiteral("vllm"));
    if (!reopen) {
        QSettings models(QDir(history).filePath(QStringLiteral("models.ini")), QSettings::IniFormat);
        models.setValue(QStringLiteral("imageInputEnabled"), true);
        models.setValue(QStringLiteral("imageInputModel"), QStringLiteral("obsolete-vision-model"));
        models.setValue(QStringLiteral("imageInputEndpoint"), QStringLiteral("http://127.0.0.1:1/v1/chat/completions"));
        models.sync();
        verify(models.status() == QSettings::NoError, "could not seed the other route's image capability");
    }
    InstalledHost host(input.runtime, trial.filePath(QStringLiteral("workspace")));
    if (!reopen) install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    waitForDirectOnly(host);
    exerciseInstalledImages(host, root, input.evidence, reopen);
    host.close();
}

QJsonArray inspectConversationStatistics(InstalledHost& host, const QString& diagnosticPath)
{
    auto* button = control<QPushButton>(host, "loomAiConversationStatistics");
    until([&] { return button->isVisible() && button->isEnabled(); }, "the saved conversation did not expose its statistics");
    button->click();
    auto* dialog = control<QDialog>(host, "loomAiConversationStatisticsDialog");
    verify(dialog->isVisible(), "the conversation statistics dialog did not open");
    const auto read = [&](const char* name) {
        const auto* value = dialog->findChild<QLabel*>(name);
        verify(value && value->isVisible(), "the conversation statistics dialog did not display each counter");
        return value->text();
    };
    for (const auto* name : {"loomAiStatisticsTasks", "loomAiStatisticsRuns", "loomAiStatisticsCompletedRuns",
                             "loomAiStatisticsCalls"}) {
        verify(read(name) == QStringLiteral("1"), "one completed answer did not record one Task, Run and model call");
    }
    const auto reported = read("loomAiStatisticsReportedCalls");
    const auto input = read("loomAiStatisticsInputTokens");
    const auto output = read("loomAiStatisticsOutputTokens");
    const auto total = read("loomAiStatisticsTotalTokens");
    verify(reported == QStringLiteral("0") || reported == QStringLiteral("1"), "reported usage was counted more than once");
    if (reported == QStringLiteral("1")) {
        bool inputValid = false, outputValid = false, totalValid = false;
        const auto inputTokens = input.toLongLong(&inputValid);
        const auto outputTokens = output.toLongLong(&outputValid);
        const auto totalTokens = total.toLongLong(&totalValid);
        verify(inputValid && outputValid && totalValid && inputTokens >= 0 && outputTokens >= 0
                   && totalTokens >= inputTokens && totalTokens - inputTokens == outputTokens,
               "reported token statistics did not add up");
    } else {
        const auto unavailable = QStringLiteral("未报告");
        verify(input == unavailable && output == unavailable && total == unavailable,
               "the dialog showed token totals that the model did not report");
    }
    auto* openDiagnostics = dialog->findChild<QPushButton*>("loomAiOpenConversationDiagnostics");
    verify(openDiagnostics && openDiagnostics->isVisible() && openDiagnostics->isEnabled(),
           "the installed statistics dialog did not expose diagnostics");
    openDiagnostics->click();
    auto* diagnostic = control<QDialog>(host, "loomAiConversationDiagnostics");
    auto* preview = control<QPlainTextEdit>(host, "loomAiConversationDiagnosticsJson");
    auto* save = control<QPushButton>(host, "loomAiExportConversationDiagnostics");
    until([&] { return diagnostic->isVisible() && save->isEnabled() && !preview->toPlainText().isEmpty(); },
          "the installed LLM did not read its scoped diagnostic snapshot");
    const auto json = preview->toPlainText().toUtf8();
    const auto snapshot = QJsonDocument::fromJson(json);
    const auto runs = snapshot.object().value("runs").toArray();
    verify(snapshot.object().value("schemaVersion").toInt() == 1 && runs.size() == 1
               && runs.first().toObject().value("status") == QStringLiteral("completed")
               && runs.first().toObject().value("modelUsage").toObject().value("completedCalls") == QStringLiteral("1")
               && !json.contains("quartz"),
           "the installed diagnostics did not separate run facts from prompt and answer text");
    verify(!QFileInfo::exists(diagnosticPath), "diagnostics were written before destination selection");
    save->click();
    auto* picker = control<QFileDialog>(host, "loomAiConversationDiagnosticsPath");
    verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, diagnosticPath)),
           "the diagnostic export picker rejected an explicit destination");
    picker->reject();
    QFile exported(diagnosticPath);
    verify(exported.open(QIODevice::ReadOnly) && exported.readAll() == snapshot.toJson(QJsonDocument::Indented),
           "the installed diagnostic export differed from its preview");
    diagnostic->reject();
    dialog->reject();
    return {reported, input, output, total};
}

void exerciseLiveCatalog(const Inputs& input, const QString& root, bool reopen)
{
    const QDir trial(root);
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    if (!reopen) {
        install(host, input.llmPackage, llm);
        host.configureHistory(prepareHistory(trial, QStringLiteral("vllm")));
    }
    host.showChat();
    waitForDirectOnly(host);
    const auto name = QStringLiteral("Quartz notebook");
    auto* workspace = control<QComboBox>(host, "loomAiWorkspace");
    if (!reopen) {
        until([&] { return workspace->isEnabled(); }, "workspace catalog did not open");
        control<QPushButton>(host, "loomAiWorkspaceActions")->click();
        auto* action = host.chat()->findChild<QAction*>("loomAiCreateWorkspace");
        verify(action != nullptr, "workspace creation action missing");
        action->trigger();
        auto* dialog = control<QInputDialog>(host, "loomAiWorkspaceName");
        dialog->setTextValue(name);
        dialog->accept();
        for (auto* menu : host.chat()->findChildren<QMenu*>()) menu->close();
        until([&] { return workspace->currentText() == name; }, "created workspace not selected");
        auto* prompt = control<QPlainTextEdit>(host, "loomAiPrompt");
        prompt->setPlainText(QStringLiteral("Reply with the single English word quartz."));
        auto* send = control<QPushButton>(host, "loomAiSend");
        until([&] { return send->isEnabled(); }, "new workspace did not accept first prompt");
        send->click();
        until([&] { return answersWith(host, "quartz") == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "no completed local model answer in the named workspace", 45000);
    }
    until([&] { return workspace->currentText() == name && control<QTreeWidget>(host, "loomAiSessions")->topLevelItemCount() == 1; },
          "workspace or membership did not survive admission/reopen");
    control<QPushButton>(host, "loomAiNew")->click();
    until([&] { return answersWith(host, "quartz") == 0; }, "scratch conversation did not clear the transcript");
    verify(!control<QPushButton>(host, "loomAiConversationStatistics")->isVisible(),
           "an unsaved draft exposed another conversation's statistics");
    control<QPushButton>(host, "loomAiHistorySearch")->click();
    control<QLineEdit>(host, "loomAiHistoryQuery")->setText("quartz");
    auto* hits = control<QListWidget>(host, "loomAiHistoryHits");
    until([&] { return hits->count() == 2; }, "expected searchable question and answer");
    auto* item = hits->item(1);
    verify(item->data(Qt::UserRole + 2).toBool(), "second result should be the completed answer");
    const auto answerId = item->data(Qt::UserRole + 1).toString();
    verify(QMetaObject::invokeMethod(hits, "itemActivated", Q_ARG(QListWidgetItem*, item)),
           "cannot open installed history hit");
    until([&] { return answersWith(host, "quartz") == 1 &&
                       control<QComboBox>(host, "loomAiOutline")->currentData() == answerId; },
          "history search did not navigate to the original model answer");
    const auto initialDiagnostic = trial.filePath(QStringLiteral("catalog-diagnostic.json"));
    const auto diagnosticPath = reopen ? trial.filePath(QStringLiteral("catalog-diagnostic-reopen.json")) : initialDiagnostic;
    const auto statistics = inspectConversationStatistics(host, diagnosticPath);
    const auto statisticsFile = QStringLiteral("catalog-statistics.json");
    if (reopen) {
        QFile checkpoint(trial.filePath(statisticsFile));
        verify(checkpoint.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(checkpoint.readAll()).array() == statistics,
               "cold reopen changed the conversation's reported call or token statistics");
        QFile initial(initialDiagnostic), restored(diagnosticPath);
        verify(initial.open(QIODevice::ReadOnly) && restored.open(QIODevice::ReadOnly) && initial.readAll() == restored.readAll(),
               "cold reopen changed the redacted diagnostic snapshot");
        workspace->setCurrentIndex(1);
        QMetaObject::invokeMethod(workspace, "activated", Q_ARG(int, 1));
        until([&] { return control<QTreeWidget>(host, "loomAiSessions")->topLevelItemCount() == 0; }, "workspace filter leaked a conversation");
        verify(!control<QPushButton>(host, "loomAiConversationStatistics")->isVisible(),
               "an unrelated workspace exposed another conversation's statistics");
        control<QPushButton>(host, "loomAiHistorySearch")->click();
        control<QLineEdit>(host, "loomAiHistoryQuery")->setText("quartz");
        until([&] { return control<QLabel>(host, "loomAiHistorySearchStatus")->text() == QStringLiteral("没有匹配的消息"); },
              "search included messages outside the selected workspace");
    } else {
        writeFixtureFile(trial, statisticsFile, QJsonDocument(statistics).toJson(QJsonDocument::Compact));
    }
    host.close();
}

void exerciseLiveTool(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    const auto history = prepareHistory(trial, QStringLiteral("vllm"));
    const auto digits = QStringLiteral("7294816350627");
    const auto name = QStringLiteral("vllm-test-code.md");
    const auto path = writeFixtureFile(trial, name, "The verification code is " + digits.toUtf8() + ".\n");

    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    install(host, input.materialPackage, materials);
    install(host, input.harnessPackage, harness);
    install(host, input.agentPackage, agent);
    install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    until([&] {
        return modeAvailable(host) && host.published<ports::MaterialToolPort>(ports::materialsKey);
    }, "the installed tool chain did not become ready");

    chooseMaterial(host, path);
    auto* upload = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    verify(upload->isVisible() && !upload->isChecked(), "synthetic material model permission was not gated");
    upload->click();
    submit(host, QStringLiteral("Call read_material with the supplied MaterialId. After the tool returns, "
        "reply with only the verification code from the material. Do not guess the digits."), true);
    expectPendingApproval(host, 45000);
    verify(answersWith(host, digits) == 0, "the model showed the material bytes before Harness approval");
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-tool-approval.png")));
    control<QPushButton>(host, "loomAiAllow")->click();
    until([&] {
        const auto citations = host.chat()->findChildren<QPushButton*>(QStringLiteral("loomAiReference"));
        const auto copies = std::count_if(citations.cbegin(), citations.cend(), [&](const auto* citation) {
            return citation->text() == name;
        });
        return control<QFrame>(host, "loomAiApproval")->isHidden()
            && control<QPushButton>(host, "loomAiStop")->isHidden()
            && answersWith(host, digits) == 1 && copies == 2;
    }, "approved vLLM tool result did not produce a completed answer and an assistant citation", 45000);
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-tool-completed.png")));
    host.close();
}

const auto workflowFile = QStringLiteral("workflow-code.md");
const auto workflowCode = QStringLiteral("62483710952");
const auto delegatedQuestion = QStringLiteral("Review the spelling in this sentence: The sky is bleue. Include the corrected word.");

int toolEvents(const InstalledHost& host, const QString& title)
{
    int count = 0;
    for (const auto* button : host.chat()->findChildren<QToolButton*>("loomAiToolProcess"))
        if (button->text() == title) ++count;
    return count;
}

QJsonObject inspectDeliverable(InstalledHost& host, const QString& kind, const QString& marker, const QString& path)
{
    auto* catalog = control<QPushButton>(host, "loomAiDeliverables");
    until([&] { return catalog->isVisible() && catalog->isEnabled(); }, "the completed report was not listed");
    catalog->click();
    auto* dialog = control<QDialog>(host, "loomAiDeliverablesDialog");
    auto* list = dialog->findChild<QListWidget*>("loomAiDeliverableList");
    verify(dialog->isVisible() && list && list->count() == 1 && list->currentItem() &&
           list->currentItem()->text().startsWith(kind + '\n'), "the catalog did not list just the expected report kind");
    const auto run = list->currentItem()->data(Qt::UserRole).toString();
    verify(!run.isEmpty(), "the deliverable has no original Run identity");
    auto* preview = dialog->findChild<QPushButton*>("loomAiPreviewDeliverable");
    verify(preview && preview->isEnabled(), "the selected deliverable has no preview action");
    preview->click();
    auto* report = dialog->findChild<QDialog*>("loomAiReportPreview");
    auto* save = report ? report->findChild<QPushButton*>("loomAiExport") : nullptr;
    verify(report && report->isVisible() && save, "the catalog did not open the report preview and export");
    save->click();
    auto* picker = report->findChild<QFileDialog*>("loomAiExportPath");
    verify(picker && QMetaObject::invokeMethod(picker, "fileSelected", Q_ARG(QString, path)),
           "the deliverable could not be exported to the isolated test directory");
    picker->reject();
    report->reject();
    QFile exportFile(path);
    verify(exportFile.open(QIODevice::ReadOnly), "the deliverable export file was not written");
    const auto markdown = QString::fromUtf8(exportFile.readAll());
    verify(markdown.contains(marker, Qt::CaseInsensitive), "exported Markdown did not contain the original deliverable");
    auto* reveal = dialog->findChild<QPushButton*>("loomAiRevealDeliverable");
    verify(reveal && reveal->isEnabled(), "the selected deliverable has no original turn action");
    reveal->click();
    const auto* outline = control<QComboBox>(host, "loomAiOutline");
    verify(!dialog->isVisible() && outline->isVisible() && outline->currentData().toString() == run,
           "reveal did not close the catalog and select the original answer");
    return {{"run", run}, {"markdown", markdown}};
}

void verifyDelegatedReviewNavigation(InstalledHost& host, const QDir& trial, const QDir& evidence, bool reopen)
{
    const auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    verify(sessions->currentItem(), "the parent conversation was not selected");
    const auto parent = sessions->currentItem()->data(0, Qt::UserRole).toString();
    verify(!parent.isEmpty(), "the parent conversation has no identity");

    auto* composer = control<QPlainTextEdit>(host, "loomAiPrompt");
    control<QPushButton>(host, "loomAiFindToggle")->setChecked(true);
    auto* outline = control<QComboBox>(host, "loomAiOutline");
    int ordinaryAnswer = -1;
    for (int i = 0; i < outline->count(); ++i) {
        if (!outline->itemData(i).toString().startsWith(QStringLiteral("question-")) &&
            outline->itemText(i).contains(QStringLiteral("marigold"), Qt::CaseInsensitive)) {
            ordinaryAnswer = i;
            break;
        }
    }
    verify(ordinaryAnswer >= 0 && QMetaObject::invokeMethod(outline, "activated", Q_ARG(int, ordinaryAnswer)),
           "could not anchor the transcript to the preceding unrelated answer");
    const auto previousRun = outline->itemData(ordinaryAnswer).toString();
    verify(outline->currentData() == previousRun, "the competing transcript anchor was not selected");

    auto* catalog = control<QPushButton>(host, "loomAiDelegatedReviews");
    verify(catalog->isVisible(), "the parent conversation has no delegated-review catalog");
    if (reopen) {
        catalog->click();
        auto* menu = control<QMenu>(host, "loomAiDelegatedReviewCatalog");
        verify(menu->isVisible() && menu->actions().size() == 1, "the cold catalog must list the single delegated review");
        menu->actions().front()->trigger();
    } else {
        auto* open = control<QPushButton>(host, "loomAiOpenDelegatedReview");
        verify(open->isVisible() && open->isEnabled(), "the delegated answer has no enabled child-session action");
        open->click();
    }
    const QPointer<QWidget> child = control<QWidget>(host, "loomAiDelegatedReview");
    until([&] { return child && child->isVisible() && !composer->isVisible(); },
          "opening the delegated session did not replace the parent composer with the read-only page");
    const auto* title = child->findChild<QLabel*>("loomAiDelegatedReviewTitle");
    verify(!child->isWindow() && title && title->text() == QStringLiteral("委派文字审阅"),
           "the delegated review was not presented as an inline child session");
    const auto* prompt = child->findChild<QPlainTextEdit*>("loomAiDelegatedReviewPrompt");
    const auto* report = child->findChild<QTextBrowser*>("loomAiDelegatedReviewReport");
    verify(prompt && prompt->isReadOnly() && prompt->toPlainText() == delegatedQuestion,
           "the child session did not show its exact read-only task");
    verify(report && report->isReadOnly() && report->toPlainText().contains("blue", Qt::CaseInsensitive),
           "the child session did not show its persisted read-only report");
    verify(child->grab().save(evidence.filePath(reopen ? "delegated-child-reopened.png" : "delegated-child.png")),
           "could not capture the child session");

    auto* exportAction = child->findChild<QPushButton*>("loomAiExportDelegatedReview");
    verify(exportAction && exportAction->isEnabled(), "the child session has no report export action");
    exportAction->click();
    auto* preview = child->findChild<QDialog*>("loomAiReportPreview");
    verify(preview && preview->isVisible(), "the child report export did not open the preview");
    auto* save = preview->findChild<QPushButton*>("loomAiExport");
    verify(save, "the report preview has no Markdown save action");
    save->click();
    auto* picker = preview->findChild<QFileDialog*>("loomAiExportPath");
    const auto exportPath = trial.filePath(reopen ? "delegated-child-reopened.md" : "delegated-child.md");
    verify(picker && QMetaObject::invokeMethod(picker, "fileSelected", Q_ARG(QString, exportPath)) &&
           QFileInfo(exportPath).size() > 0, "the child report could not be exported to Markdown");
    picker->reject();
    preview->reject();
    auto* back = child->findChild<QPushButton*>("loomAiReturnFromDelegatedReview");
    verify(back, "the child session has no parent return action");
    back->click();
    until([&] {
        const auto run = outline->currentData().toString();
        return (!child || !child->isVisible()) && composer->isVisible() && outline->isVisible() &&
               !run.isEmpty() && run != previousRun && !run.startsWith(QStringLiteral("question-"));
    }, "return did not navigate from the unrelated answer to the original parent answer");
    writeFixtureFile(trial, reopen ? "delegated-return-reopened.txt" : "delegated-return.txt",
                     outline->currentData().toString().toUtf8());
    verify(sessions->currentItem() && sessions->currentItem()->data(0, Qt::UserRole).toString() == parent,
           "return changed the selected parent conversation");
    const auto answers = control<QScrollArea>(host, "loomAiTranscriptScroll")->findChildren<QTextBrowser*>();
    const auto hasAnswer = [&](const QString& marker) {
        return std::count_if(answers.cbegin(), answers.cend(), [&](const auto* answer) {
            return answer->toPlainText().contains(marker, Qt::CaseInsensitive);
        }) == 1;
    };
    verify(hasAnswer(QStringLiteral("marigold")) && hasAnswer(QStringLiteral("blue")),
           "the parent transcript changed after returning from the child review");
}

void exerciseDelegatedReview(const Inputs& input, const QString& root, bool reopen)
{
    const QDir trial(root);
    InstalledHost host(input.runtime, trial.absoluteFilePath("workspace"));
    if (!reopen) {
        install(host, input.llmPackage, llm);
        install(host, input.harnessPackage, harness);
        install(host, input.agentPackage, agent);
        host.configureHistory(prepareHistory(trial, "vllm"));
    }
    host.showChat();
    if (!reopen) {
        until([&] { return modeAvailable(host); }, "delegation providers not ready");
        const auto path = writeFixtureFile(trial, "parent-only.md", "ATTACHMENT_FOR_PARENT_ONLY_741\n");
        chooseMaterial(host, path);
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        submit(host, "PARENT_HISTORY_741. Reply with only the word marigold.");
        until([&] { return answersWith(host, "marigold", Qt::CaseInsensitive) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "parent history turn did not complete", 65000);
        chooseMaterial(host, writeFixtureFile(trial, "excluded.md", "DRAFT_ATTACHMENT_PRIVATE_741\n"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
        auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
        until([&] { return presets->findData("delegated-review") >= 0; }, "delegated-review preset unavailable");
        presets->setCurrentIndex(presets->findData("delegated-review"));
        verify(QMetaObject::invokeMethod(presets, "activated", Q_ARG(int, presets->currentIndex())),
               "could not activate delegated-review in the preset picker");
        auto* scope = control<QLabel>(host, "loomAiDelegationScope");
        auto* draft = control<QLabel>(host, "loomAiMaterial");
        verify(scope->isVisible() && scope->text().contains(QStringLiteral("仅发送本轮输入的文字")),
               "composer did not show text-only delegation scope");
        verify(draft->isVisible() && draft->text().contains("excluded.md") &&
               !control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isVisible(),
               "delegation composer did not retain the selected file in the draft");
        submit(host, delegatedQuestion, true);
    }
    until([&] {
        return toolEvents(host, QStringLiteral("委派审阅已完成")) == 1 && answersWith(host, "blue", Qt::CaseInsensitive) == 1 &&
               control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "delegated report or public child completion missing", 65000);
    verify(toolEvents(host, QStringLiteral("委派审阅已开始")) == 1 &&
           toolEvents(host, QStringLiteral("资料读取申请")) == 0 &&
           toolEvents(host, QStringLiteral("资料读取完成")) == 0, "wrong delegated event or tool count");
    if (reopen) waitForDirectOnly(host);
    auto* preview = reportForAnswer(host, "blue");
    verify(preview, "delegated answer has no report action");
    control<QScrollArea>(host, "loomAiTranscriptScroll")->ensureWidgetVisible(preview, 0, 10);
    host.capture(QDir(input.evidence).absoluteFilePath(reopen ? "delegated-review-reopened.png" : "delegated-review.png"));
    preview->click();
    auto* dialog = control<QDialog>(host, "loomAiReportPreview");
    auto* body = dialog->findChild<QTextBrowser*>();
    verify(dialog->isVisible() && body && body->toPlainText().contains("blue", Qt::CaseInsensitive),
           "delegated Markdown report did not contain the review");
    const auto report = body->toPlainText().toUtf8();
    if (reopen) {
        QFile previous(trial.absoluteFilePath("original-report.txt"));
        verify(previous.open(QIODevice::ReadOnly) && previous.readAll() == report,
               "cold reopen changed the original delegated Markdown report");
    } else {
        writeFixtureFile(trial, "original-report.txt", report);
    }
    dialog->reject();
    verifyDelegatedReviewNavigation(host, trial, QDir(input.evidence), reopen);
    if (!reopen) {
        host.remove(agent);
        host.remove(harness);
        waitForDirectOnly(host);
    }
    host.close();
}

void exerciseScheduledWorkflow(const Inputs& input, const QString& root, const QString& phase)
{
    const QDir trial(root);
    InstalledHost host(input.runtime, trial.absoluteFilePath("workspace"));
    verify(!host.chat(), "scheduled host opened the AI view before the test requested it");
    if (phase == "scheduled-init") {
        const auto history = prepareHistory(trial, "vllm");
        install(host, input.materialPackage, materials);
        install(host, input.harnessPackage, harness);
        install(host, input.agentPackage, agent);
        install(host, input.llmPackage, llm);
        host.configureEntry("loom.ai.harness", {{"journalDir", trial.absoluteFilePath("journal")}});
        host.configureEntry("loom.ai.agent", {{"workflowDir", trial.absoluteFilePath("workflows")}});
        host.configureHistory(history);
        host.showChat();
        until([&] { return control<QPushButton>(host, "loomAiSend")->isEnabled() ||
                           control<QPushButton>(host, "loomAiOpenHistory")->isHidden(); }, "scheduled history did not open");
    } else if (phase == "scheduled-create") {
        host.showChat();
        auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
        auto* open = control<QPushButton>(host, "loomAiScheduledWorkflows");
        until([&] { return sessions->topLevelItemCount() == 1 && open->isVisible() && open->isEnabled(); },
              "scheduled workspace did not expose the appointment action");
        verify(sessions->topLevelItem(0)->data(0, Qt::UserRole).toString() == QStringLiteral("scheduled-proof-conversation"),
               "appointment opened in a different conversation");
        open->click();
        auto* dialog = control<QDialog>(host, "loomAiScheduledWorkflowDialog");
        verify(dialog->isVisible(), "appointment dialog did not open");
        auto* rows = control<QListWidget>(host, "loomAiScheduledWorkflowRows");
        auto* choose = control<QPushButton>(host, "loomAiScheduledWorkflowChoose");
        const auto waitForCreation = [&] {
            try {
                until([&] { return choose->isVisible() && choose->isEnabled(); },
                      "installed providers did not enable scheduled workflow creation");
            } catch (...) {
                std::cerr << "Scheduled creation readiness: agent=" << host.published<ports::AgentPort>(ports::agentKey)
                          << " harness=" << host.published<ports::HarnessPort>(ports::harnessKey)
                          << " materials=" << host.published<ports::MaterialToolPort>(ports::materialsKey)
                          << " preset=" << (control<QComboBox>(host, "loomAiAgentPreset")->findData("material-workflow") >= 0)
                          << " model=" << control<QPushButton>(host, "loomAiModel")->text().toStdString() << '\n';
                throw;
            }
        };
        waitForCreation();
        const auto due = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch() + 13);
        const auto expires = due.addSecs(120);
        const auto approve = [&](const QString& name, const QByteArray& bytes, const QString& prompt, bool capture) {
            const auto path = writeFixtureFile(trial, name, bytes);
            waitForCreation();
            choose->click();
            QFileDialog* picker = nullptr;
            until([&] {
                picker = dialog->findChild<QFileDialog*>("loomAiScheduledWorkflowPicker");
                return picker && picker->isVisible();
            }, "enabled appointment picker did not open its Qt file dialog");
            verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
                   "could not select synthetic material");
            picker->reject();
            control<QPlainTextEdit>(host, "loomAiScheduledWorkflowPrompt")->setPlainText(prompt);
            control<QDateTimeEdit>(host, "loomAiScheduledWorkflowDue")->setDateTime(due);
            control<QDateTimeEdit>(host, "loomAiScheduledWorkflowExpires")->setDateTime(expires);
            auto* review = control<QPushButton>(host, "loomAiScheduledWorkflowReviewButton");
            verify(review->isEnabled(), "appointment review was not available");
            review->click();
            until([&] {
                auto* approval = host.chat()->findChild<QDialog*>("loomAiScheduledWorkflowReviewDialog");
                return approval && approval->isVisible();
            }, "appointment did not open explicit approval");
            auto* approval = control<QDialog>(host, "loomAiScheduledWorkflowReviewDialog");
            const auto expectedDigest = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
            const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
            verify(control<QLabel>(host, "loomAiScheduledWorkflowReviewMaterial")->text() == name &&
                   control<QLabel>(host, "loomAiScheduledWorkflowReviewSha256")->text() == expectedDigest &&
                   control<QLabel>(host, "loomAiScheduledWorkflowReviewModel")->text() == model &&
                   control<QLabel>(host, "loomAiScheduledWorkflowReviewEndpoint")->text() == qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT") &&
                   control<QPlainTextEdit>(host, "loomAiScheduledWorkflowReviewPrompt")->toPlainText() == prompt &&
                   control<QPlainTextEdit>(host, "loomAiScheduledWorkflowReviewPreview")->toPlainText() == QString::fromUtf8(bytes),
                   "appointment confirmation lost the precise bytes, route, or prompt");
            verify(control<QLabel>(host, "loomAiScheduledWorkflowReviewDue")->text().contains(
                       due.toUTC().toString(Qt::ISODateWithMs)) &&
                   control<QLabel>(host, "loomAiScheduledWorkflowReviewExpires")->text().contains(
                       expires.toUTC().toString(Qt::ISODateWithMs)), "approval showed the wrong execution or expiry time");
            if (capture) verify(approval->grab().save(QDir(input.evidence).filePath("scheduled-workflow-approval.png")),
                               "could not capture the explicit appointment approval");
            control<QPushButton>(host, "loomAiScheduledWorkflowConfirm")->click();
            until([&] {
                const auto records = rows->findItems(name, Qt::MatchStartsWith);
                return records.size() == 1 && records.front()->text().contains(QStringLiteral("已预约"));
            }, "authorized workflow was not armed");
        };
        const auto approvedName = QStringLiteral("scheduled-proof.md");
        const auto cancelledName = QStringLiteral("scheduled-revoked.md");
        approve(approvedName, QStringLiteral("Sample label: 榆树.\nVerification code: 91468253071.\n").toUtf8(),
                QStringLiteral("Respond with only the verification code from the scheduled document."), true);
        approve(cancelledName, "Private revoked code: 76310429852.\n", "Do not execute this revoked scheduled summary.", false);
        const auto revoked = rows->findItems(cancelledName, Qt::MatchStartsWith);
        verify(revoked.size() == 1, "cannot locate the second authorized appointment");
        const auto revokedId = revoked.front()->data(Qt::UserRole).toString();
        rows->setCurrentItem(revoked.front());
        auto* cancel = control<QPushButton>(host, "loomAiScheduledWorkflowCancel");
        verify(cancel->isEnabled(), "upcoming workflow is not cancellable");
        cancel->click();
        until([&] {
            const auto records = rows->findItems(cancelledName, Qt::MatchStartsWith);
            return records.size() == 1 && records.front()->text().contains(QStringLiteral("已取消"));
        }, "revoked appointment did not show a terminal state");
        until([&] {
            QFile timing(trial.filePath("journal/workflow-schedules/schedules.json"));
            if (!timing.open(QIODevice::ReadOnly)) return false;
            const auto entries = QJsonDocument::fromJson(timing.readAll()).object().value("entries").toArray();
            return std::any_of(entries.cbegin(), entries.cend(), [&](const auto& value) {
                const auto entry = value.toObject();
                return entry.value("id").toString() == revokedId && entry.value("cancelled").toBool();
            });
        }, "revoked appointment was not durably cancelled in Harness");
        verify(QDateTime::currentMSecsSinceEpoch() < due.toMSecsSinceEpoch(), "host did not close before the selected occurrence");
        verify(dialog->grab().save(QDir(input.evidence).filePath("scheduled-workflow-armed-and-revoked.png")),
               "could not capture the armed and revoked appointments");
    } else {
        const bool delivery = phase == "scheduled-deliver";
        verify(delivery || phase == "scheduled-reopen", "unknown scheduled workflow phase");
        if (delivery) {
            until([&] { return QFileInfo::exists(trial.filePath("headless-model-replied")); },
                  "due workflow never completed a model request while its view was closed", 80000);
            verify(!host.chat(), "AI view opened before the headless model request completed");
        }
        host.showChat();
        until([&] {
            return answersWith(host, "91468253071") == 1 &&
                control<QPushButton>(host, "loomAiStop")->isHidden() &&
                toolEvents(host, QStringLiteral("资料读取完成")) == 1 &&
                toolEvents(host, QStringLiteral("工作流 · 摘要完成")) == 1;
        }, "scheduled work did not render its completed answer and workflow steps");
        verify(toolEvents(host, QStringLiteral("资料读取申请")) == 1 &&
               toolEvents(host, QStringLiteral("用户允许本次读取")) == 1, "scheduled material was approved more than once");
        auto* report = reportForAnswer(host, "91468253071");
        verify(report != nullptr, "scheduled answer left no report");
        control<QScrollArea>(host, "loomAiTranscriptScroll")->ensureWidgetVisible(report, 0, 10);
        host.capture(QDir(input.evidence).filePath(delivery ? "scheduled-workflow-delivered.png" : "scheduled-workflow-reopened.png"));
        verify(answersWith(host, QStringLiteral("UNRELATED_OLD_ANSWER")) == 1,
               "the scheduled report conversation did not render the earlier ordinary answer");
        const auto catalog = inspectDeliverable(host, QStringLiteral("资料摘要"), QStringLiteral("91468253071"),
                                               trial.filePath(phase + "-deliverable.md"));
        writeFixtureFile(trial, phase + "-deliverable.json", QJsonDocument(catalog).toJson(QJsonDocument::Compact));
        if (!delivery) {
            QElapsedTimer passive;
            passive.start();
            until([&] { return passive.elapsed() >= 2100; }, "cold scheduled view did not remain open for a polling interval");
        }
    }
    host.close();
}

void exerciseRecurringWorkflow(const Inputs& input, const QString& root, const QString& phase)
{
    const QDir trial(root);
    const QString name = QStringLiteral("scheduled-proof.md");
    const QString prompt = QStringLiteral("Respond with only the verification code from the scheduled document.");
    const QByteArray bytes = QStringLiteral("Sample label: 榆树.\nVerification code: 91468253071.\n").toUtf8();
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    InstalledHost host(input.runtime, trial.absoluteFilePath("workspace"));
    verify(!host.chat(), "recurring workflow host opened the AI view before the test requested it");
    if (phase == "recurring-create") {
        host.showChat();
        auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
        auto* open = control<QPushButton>(host, "loomAiScheduledWorkflows");
        until([&] { return sessions->topLevelItemCount() == 1 && open->isVisible() && open->isEnabled(); },
              "recurring appointment manager did not become available");
        verify(sessions->topLevelItem(0)->data(0, Qt::UserRole).toString() == "scheduled-proof-conversation",
               "recurring appointment manager opened in a different conversation");
        open->click();
        auto* dialog = control<QDialog>(host, "loomAiScheduledWorkflowDialog");
        auto* kind = control<QComboBox>(host, "loomAiScheduledWorkflowKind");
        auto* choose = control<QPushButton>(host, "loomAiScheduledWorkflowChoose");
        const int cron = kind->findData("cron");
        verify(cron >= 0, "recurring appointment did not offer Cron");
        until([&] {
            return dialog->isVisible() && choose->isEnabled() &&
                kind->model()->flags(kind->model()->index(cron, 0)).testFlag(Qt::ItemIsEnabled);
        }, "installed calendar and workflow providers did not enable Cron creation");
        kind->setCurrentIndex(cron);
        control<QLineEdit>(host, "loomAiScheduledWorkflowCron")->setText("* * * * *");
        control<QComboBox>(host, "loomAiScheduledWorkflowZone")->setCurrentText("UTC");
        control<QSpinBox>(host, "loomAiScheduledWorkflowMaxRuns")->setValue(2);
        control<QPlainTextEdit>(host, "loomAiScheduledWorkflowPrompt")->setPlainText(prompt);
        const auto path = writeFixtureFile(trial, name, bytes);
        choose->click();
        QFileDialog* picker = nullptr;
        until([&] {
            picker = dialog->findChild<QFileDialog*>("loomAiScheduledWorkflowPicker");
            return picker && picker->isVisible();
        }, "recurring workflow did not open its file picker");
        verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
               "recurring fixture could not select the original text");
        picker->reject();
        // Leave enough of the current minute for provider registration and host shutdown.
        until([] { return QDateTime::currentMSecsSinceEpoch() % 60000 < 45000; },
              "could not obtain a usable UTC minute for appointment creation", 17000);
        const auto expires = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch() + 300);
        control<QDateTimeEdit>(host, "loomAiScheduledWorkflowExpires")->setDateTime(expires);
        auto* review = control<QPushButton>(host, "loomAiScheduledWorkflowReviewButton");
        until([&] { return review->isEnabled(); }, "recurring workflow review was not enabled");
        review->click();
        until([&] {
            const auto* approval = host.chat()->findChild<QDialog*>("loomAiScheduledWorkflowReviewDialog");
            return approval && approval->isVisible();
        }, "recurring workflow did not require explicit permission");
        auto* approval = control<QDialog>(host, "loomAiScheduledWorkflowReviewDialog");
        const auto hash = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        verify(control<QLabel>(host, "loomAiScheduledWorkflowReviewMaterial")->text() == name &&
               control<QLabel>(host, "loomAiScheduledWorkflowReviewSha256")->text() == hash &&
               control<QLabel>(host, "loomAiScheduledWorkflowReviewModel")->text() == model &&
               control<QLabel>(host, "loomAiScheduledWorkflowReviewEndpoint")->text() == qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT") &&
               control<QPlainTextEdit>(host, "loomAiScheduledWorkflowReviewPrompt")->toPlainText() == prompt &&
               control<QPlainTextEdit>(host, "loomAiScheduledWorkflowReviewPreview")->toPlainText() == QString::fromUtf8(bytes),
               "recurring permission did not show the precise snapshot, instruction and model");
        verify(control<QLabel>(host, "loomAiScheduledWorkflowReviewRule")->text() == "Cron * * * * *" &&
               control<QLabel>(host, "loomAiScheduledWorkflowReviewZone")->text() == "UTC" &&
               control<QLabel>(host, "loomAiScheduledWorkflowReviewMaxRuns")->text() == "2" &&
               control<QLabel>(host, "loomAiScheduledWorkflowReviewExpires")->text().contains(
                   expires.toUTC().toString(Qt::ISODateWithMs)),
               "recurring permission did not show the approved rule, UTC zone, count and expiry");
        verify(approval->grab().save(QDir(input.evidence).filePath("recurring-workflow-approval.png")),
               "could not capture recurring permission");
        control<QPushButton>(host, "loomAiScheduledWorkflowConfirm")->click();
        auto* rows = control<QListWidget>(host, "loomAiScheduledWorkflowRows");
        until([&] {
            const auto matching = rows->findItems(name, Qt::MatchStartsWith);
            return matching.size() == 1 && matching.front()->text().contains(QStringLiteral("已预约")) &&
                   matching.front()->text().contains(QStringLiteral("0/2 次"));
        }, "approved UTC Cron workflow did not become armed");
    } else {
        const bool first = phase == "recurring-first";
        const bool second = phase == "recurring-second";
        verify(first || second || phase == "recurring-reopen", "unknown recurring workflow phase");
        if (first || second) {
            until([&] { return QFileInfo::exists(trial.filePath(phase + "-headless-replied")); },
                  "due recurring workflow never completed a model call with its view closed", 80000);
        } else {
            QElapsedTimer idle;
            idle.start();
            until([&] { return idle.elapsed() >= 2100; }, "terminal recurring host did not finish a polling interval");
        }
        verify(!host.chat(), "recurring workflow opened the AI view during headless settlement");
        host.showChat();
        const int expected = first ? 1 : 2;
        until([&] {
            return answersWith(host, "91468253071") == expected &&
                control<QPushButton>(host, "loomAiStop")->isHidden() &&
                toolEvents(host, QStringLiteral("资料读取完成")) == expected &&
                toolEvents(host, QStringLiteral("工作流 · 摘要完成")) == expected;
        }, "recurring workflow did not restore the exact completed answers and timeline");
        verify(toolEvents(host, QStringLiteral("资料读取申请")) == expected &&
               toolEvents(host, QStringLiteral("用户允许本次读取")) == expected, "recurring Run approval count changed");
        if (!first) {
            auto* open = control<QPushButton>(host, "loomAiScheduledWorkflows");
            until([&] { return open->isVisible() && open->isEnabled(); }, "exhausted recurring workflow was not visible");
            open->click();
            auto* rows = control<QListWidget>(host, "loomAiScheduledWorkflowRows");
            until([&] {
                const auto matching = rows->findItems(name, Qt::MatchStartsWith);
                return matching.size() == 1 && matching.front()->text().contains(QStringLiteral("次数已用完")) &&
                       matching.front()->text().contains(QStringLiteral("2/2 次"));
            }, "the recurring workflow did not display its exhausted cap");
            if (second) {
                until([&] {
                    QFile timing(trial.filePath("journal/workflow-recurring-schedules/schedules.json"));
                    if (!timing.open(QIODevice::ReadOnly)) return false;
                    const auto entries = QJsonDocument::fromJson(timing.readAll()).object().value("entries").toArray();
                    return entries.size() == 1 && entries.first().toObject().value("cancelled").toBool();
                }, "Harness did not retire future timing after the final ACK");
            }
        }
        auto* report = reportForAnswer(host, "91468253071");
        verify(report != nullptr, "recurring result left no report");
        control<QScrollArea>(host, "loomAiTranscriptScroll")->ensureWidgetVisible(report, 0, 10);
        host.capture(QDir(input.evidence).filePath(phase + ".png"));
    }
    host.close();
}

void exerciseWorkflow(const Inputs& input, const QString& root, const QString& phase)
{
    const QDir trial(root);
    const bool retry = phase == "workflow-retry" || phase == "workflow-unknown";
    const bool reopen = phase == "reopen-workflow";
    InstalledHost host(input.runtime, trial.absoluteFilePath("workspace"));
    if (!retry && !reopen) {
        const auto history = prepareHistory(trial, "vllm");
        install(host, input.materialPackage, materials);
        install(host, input.harnessPackage, harness);
        install(host, input.agentPackage, agent);
        install(host, input.llmPackage, llm);
        host.configureEntry("loom.ai.harness", {{"journalDir",trial.absoluteFilePath("journal")}});
        host.configureEntry("loom.ai.agent", {{"workflowDir",trial.absoluteFilePath("workflows")}});
        host.configureHistory(history);
    }
    host.showChat();
    until([&] { return modeAvailable(host); }, "workflow Agent unavailable");
    if (retry) {
        until([&] { return host.chat()->findChild<QPushButton*>("loomAiRetry") != nullptr; },
              "cold history lacked an explicit retry");
        const auto previous = host.chat()->findChildren<QPushButton*>("loomAiRetry").size();
        host.chat()->findChildren<QPushButton*>("loomAiRetry").last()->click();
        auto* consent = host.chat()->findChild<QDialog*>("loomAiRetryConsent");
        verify(consent != nullptr, "workflow retry skipped model consent");
        consent->findChild<QPushButton*>("loomAiConfirmRetry")->click();
        if (phase == "workflow-unknown") {
            until([&] { return host.chat()->findChildren<QPushButton*>("loomAiRetry").size() > previous; },
                  "uncertain receipt did not terminate the new Run");
            verify(toolEvents(host, QStringLiteral("资料读取申请")) == 1, "uncertain action requested another approval");
            host.close();
            return;
        }
    } else if (!reopen) {
        control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
        auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
        until([&] { return presets->findData("material-workflow") >= 0; }, "installed workflow preset unavailable");
        presets->setCurrentIndex(presets->findData("material-workflow"));
        chooseMaterial(host, writeFixtureFile(trial, workflowFile, "Verification code: " + workflowCode.toUtf8() + ".\n"));
        control<QCheckBox>(host, "loomAiAllowMaterialUpload")->click();
        submit(host, QStringLiteral("Respond with only the verification code from the selected document."), true);
        expectPendingApproval(host);
        verify(answersWith(host, workflowCode) == 0, "read before workflow approval");
        control<QPushButton>(host, phase == "workflow-deny" ? "loomAiDeny" : "loomAiAllow")->click();
        if (phase == "workflow-deny" || phase == "workflow-crash") {
            until([&] { return host.chat()->findChild<QPushButton*>("loomAiRetry") != nullptr; },
                  "failed or denied workflow did not settle");
            verify(answersWith(host, workflowCode) == 0, "failed workflow published a material answer");
            host.close();
            return;
        }
    }
    until([&] { return answersWith(host, workflowCode) == 1 &&
        control<QPushButton>(host, "loomAiStop")->isHidden() && toolEvents(host, QStringLiteral("资料读取完成")) == 1; },
          "workflow did not summarize the authorized document", 65000);
    until([&] { return toolEvents(host, QStringLiteral("工作流 · 摘要完成")) == 1 &&
        toolEvents(host, retry ? QStringLiteral("工作流 · 复用已获批的读取") :
                                 QStringLiteral("工作流 · 资料读取完成")) == 1; },
          "missing workflow read/summary stages in the public timeline");
    verify(toolEvents(host, QStringLiteral("用户允许本次读取")) == 1 &&
           toolEvents(host, QStringLiteral("资料读取申请")) == 1, "workflow approved the same read more than once");
    // Each Run has its own question reference. The completed assistant adds its own citation.
    auto* answer = host.chat()->findChild<QTextBrowser*>();
    verify(answer && answer->toPlainText().contains(workflowCode), "missing workflow response");
    const auto references = answer->parentWidget()->findChildren<QPushButton*>("loomAiReference");
    verify(references.size() == 1 && references.front()->text() == workflowFile, "missing assistant citation");
    const auto journal = QDir(trial.absoluteFilePath("journal")).entryList({"*.json"}, QDir::Files);
    verify(journal.size() == 1, "workflow produced additional material actions");
    host.capture(QDir(input.evidence).absoluteFilePath(retry ? "workflow-resumed.png" :
        reopen ? "workflow-reopened.png" : "workflow-completed.png"));
    host.close();
}

QList<QCheckBox*> planSteps(InstalledHost& host)
{
    return host.chat()->findChildren<QCheckBox*>(QStringLiteral("loomAiPlanStep"));
}

void awaitPlan(InstalledHost& host)
{
    const auto draftStepLabel = QStringLiteral("计划步骤");
    const auto presetLabel = QStringLiteral("本轮 Agent 预设");
    until([&] {
        verify(control<QFrame>(host, "loomAiApproval")->isHidden(), "text-only planning requested approval");
        verify(host.chat()->findChildren<QPushButton*>(QStringLiteral("loomAiReference")).isEmpty(),
            "text-only planning rendered a material reference");
        for (auto* item : host.chat()->findChildren<QToolButton*>(QStringLiteral("loomAiToolProcess"))) {
            verify(item->text() == presetLabel || item->text() == draftStepLabel,
                "text-only planning emitted a tool or approval event");
        }
        return !planSteps(host).isEmpty() && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the installed plan preset did not complete with an interactive checklist", 45000);
}

QJsonObject capturePlan(InstalledHost& host, const QString& evidence)
{
    QJsonArray steps;
    QStringList labels;
    for (const auto* step : planSteps(host)) {
        const auto id = step->property("stepId").toString();
        const auto label = step->accessibleName();
        verify(!id.isEmpty() && !label.isEmpty(), "completed plan step has no stable identity or accessible text");
        steps.append(QJsonObject{{"id", id}, {"text", label}, {"checked", step->isChecked()}});
        labels.append(label);
    }
    host.capture(evidence);
    control<QPushButton>(host, "loomAiReport")->click();
    auto* report = control<QDialog>(host, "loomAiReportPreview");
    const auto* body = report->findChild<QTextBrowser*>();
    verify(report->isVisible() && body, "the completed plan did not open a Markdown report");
    const auto text = body->toPlainText();
    verify(text.contains(QStringLiteral("kettle"), Qt::CaseInsensitive)
        && std::all_of(labels.cbegin(), labels.cend(), [&](const auto& label) { return text.contains(label); }),
        "the completed report did not contain the model-generated plan steps");
    report->reject();
    return {{"steps", steps}, {"report", text}};
}

void exerciseLivePlan(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    const auto history = prepareHistory(trial, QStringLiteral("vllm"));
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    install(host, input.materialPackage, materials);
    install(host, input.harnessPackage, harness);
    install(host, input.agentPackage, agent);
    install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    until([&] { return modeAvailable(host); }, "the installed Agent did not become available for planning");
    control<QComboBox>(host, "loomAiMode")->setCurrentIndex(1);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return presets->isVisible() && presets->findData(QStringLiteral("plan")) >= 0; },
        "the installed Agent and LLM did not negotiate the plan preset");
    presets->setCurrentIndex(presets->findData(QStringLiteral("plan")));
    submit(host, QStringLiteral("Give three brief steps to make a cup of tea. Include the word kettle in a step."), true);
    awaitPlan(host);
    auto* firstStep = planSteps(host).first();
    verify(!firstStep->isChecked(), "a new plan step was already checked");
    firstStep->click();
    until([&] {
        const auto steps = planSteps(host);
        if (steps.isEmpty()) return false;
        return steps.first()->isChecked() && control<QLabel>(host, "loomAiPlanProgress")->text()
            .contains(QStringLiteral("1 / %1").arg(steps.size()));
    }, "the installed checklist did not display the saved checked step");
    auto completed = capturePlan(host, QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-plan-completed.png")));
    completed.insert("catalog", inspectDeliverable(host, QStringLiteral("计划"), QStringLiteral("kettle"),
                                                   trial.filePath("plan-deliverable.md")));
    writeFixtureFile(trial, QStringLiteral("plan-proof.json"), QJsonDocument(completed).toJson(QJsonDocument::Compact));
    host.remove(agent);
    host.remove(harness);
    host.remove(materials);
    waitForDirectOnly(host);
    host.close();
}

void exercisePlanReopen(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    host.showChat();
    waitForDirectOnly(host);
    awaitPlan(host);
    QFile checkpoint(trial.absoluteFilePath(QStringLiteral("plan-proof.json")));
    verify(checkpoint.open(QIODevice::ReadOnly), "the original plan evidence is unavailable");
    const auto expected = QJsonDocument::fromJson(checkpoint.readAll()).object();
    auto reopened = capturePlan(host, QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-plan-reopened.png")));
    reopened.insert("catalog", inspectDeliverable(host, QStringLiteral("计划"), QStringLiteral("kettle"),
                                                  trial.filePath("plan-deliverable-reopened.md")));
    verify(reopened == expected, "the LLM-only host changed the reopened checklist, report, or catalog");
    host.close();
}

QDialog* openSummary(InstalledHost& host)
{
    auto* marker = control<QPushButton>(host, "loomAiContextSummary");
    until([&] { return marker->isVisible() && marker->isEnabled(); }, "summary command was not available in the installed LLM");
    marker->click();
    QDialog* dialog = nullptr;
    until([&] {
        dialog = host.chat()->findChild<QDialog*>(QStringLiteral("loomAiSummaryDialog"));
        return dialog && dialog->isVisible();
    }, "the installed LLM did not open the context summary editor");
    return dialog;
}

void expectOriginalSummaryTurns(InstalledHost& host)
{
    until([&] { return answersWith(host, summaryFirst) == 1 && answersWith(host, summaryRecent) == 1; },
        "the two original answers were unavailable in the public transcript");
}

void exerciseLiveSummary(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    const auto history = prepareHistory(trial, QStringLiteral("vllm"));
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    install(host, input.llmPackage, llm);
    host.configureHistory(history);
    host.showChat();
    waitForDirectOnly(host);
    submit(host, QStringLiteral("This fictional storage exercise concerns a blue cabinet in the north room. The blue "
        "cabinet has three shelves. The ordinary records are kept on its lower shelf, the reusable metal clips are "
        "behind the empty boxes on its middle shelf, and unused paper labels sit in a tray on its upper shelf. For "
        "this synthetic conversation, acknowledge the storage instructions with only the word sequoia."));
    until([&] {
        return answersWith(host, summaryFirst) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the installed LLM did not complete the first synthetic history turn", 45000);
    submit(host, QStringLiteral("For the second entry only, acknowledge with the single lowercase word violet."));
    until([&] {
        return answersWith(host, summaryRecent) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the installed LLM did not complete the recent synthetic history turn", 45000);

    auto* dialog = openSummary(host);
    auto* generate = dialog->findChild<QPushButton*>(QStringLiteral("loomAiSummaryGenerate"));
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("loomAiSummaryApply"));
    const auto* source = dialog->findChild<QPlainTextEdit*>(QStringLiteral("loomAiSummarySource"));
    const auto* target = dialog->findChild<QLabel*>(QStringLiteral("loomAiSummaryTarget"));
    const auto* preview = dialog->findChild<QPlainTextEdit*>(QStringLiteral("loomAiSummaryPreview"));
    verify(generate && apply && source && target && preview, "the summary editor did not expose its user controls");
    verify(generate->isEnabled() && apply->isHidden() && preview->toPlainText().isEmpty(),
        "opening the summary editor did not preserve the explicit generate and apply steps");
    const auto original = source->toPlainText();
    verify(original.contains(QStringLiteral("blue cabinet")) && original.contains(summaryFirst) && !original.contains(summaryRecent),
        "the summary's selected public prefix included the wrong turns");
    verify(target->text().contains(qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"))
        && target->text().contains(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", "http://127.0.0.1:8000/v1/chat/completions")),
        "the summary editor did not show the selected local model and receiving endpoint");
    generate->click();
    until([&] { return apply->isVisible() && apply->isEnabled(); }, "local vLLM did not generate a summary preview", 45000);
    const auto text = preview->toPlainText();
    verify(!text.trimmed().isEmpty() && text.toUtf8().size() < original.toUtf8().size(),
        "the model did not generate a shorter preview of the selected public turns");
    verify(control<QPushButton>(host, "loomAiContextSummary")->text() == QStringLiteral("会话摘要"),
        "the summary preview became active before the explicit apply action");
    verify(dialog->grab().save(QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-summary-preview.png"))),
        "failed to capture the real summary preview dialog");
    apply->click();
    until([&] { return control<QPushButton>(host, "loomAiContextSummary")->text() == QStringLiteral("摘要已启用"); },
        "the installed LLM did not display the saved active summary");
    expectOriginalSummaryTurns(host);
    writeFixtureFile(trial, QStringLiteral("summary-proof.txt"), text.toUtf8());
    host.close();
}

void exerciseSummaryReopen(const Inputs& input, const QString& root)
{
    const QDir trial(root);
    InstalledHost host(input.runtime, trial.absoluteFilePath(QStringLiteral("workspace")));
    host.showChat();
    waitForDirectOnly(host);
    expectOriginalSummaryTurns(host);
    verify(control<QPushButton>(host, "loomAiContextSummary")->text() == QStringLiteral("摘要已启用"),
        "a fresh installed LLM process did not recover the active summary marker");
    host.capture(QDir(input.evidence).absoluteFilePath(QStringLiteral("vllm-summary-reopened.png")));

    QFile checkpoint(trial.absoluteFilePath(QStringLiteral("summary-proof.txt")));
    verify(checkpoint.open(QIODevice::ReadOnly), "the original local vLLM summary evidence is unavailable");
    auto* dialog = openSummary(host);
    const auto* saved = dialog->findChild<QPlainTextEdit*>(QStringLiteral("loomAiSavedSummary"));
    auto* restore = dialog->findChild<QPushButton*>(QStringLiteral("loomAiRestoreFullHistory"));
    verify(saved && saved->toPlainText().toUtf8() == checkpoint.readAll() && restore && restore->isEnabled(),
        "the reopened summary text differs from the preview or cannot be restored");
    restore->click();
    until([&] { return control<QPushButton>(host, "loomAiContextSummary")->text() == QStringLiteral("会话摘要"); },
        "restoring the full context did not remove the active summary marker");
    expectOriginalSummaryTurns(host);
    host.close();
}

void child(const QStringList& original, const QString& phase, const QString& directory)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    const QDir runtime(original.first());
    process.setWorkingDirectory(runtime.absolutePath());
    const auto executable = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    auto arguments = original + QStringList{phase, directory};
    if (phase.startsWith("default-history-")) arguments << "--workspace=" + defaultHistoryTestWorkspace(directory, phase);
    process.start(runtime.absoluteFilePath(executable), arguments);
    verify(process.waitForStarted(), "failed to launch an isolated test process");
    if (phase == "workflow-crash" || phase == "goal-crash" || phase == "workflow-template-start") {
        // The loopback fixture holds the first summary response. At this point
        // the read receipt is durable but the public Run still lacks a result.
        const auto marker = QDir(directory).absoluteFilePath(phase == "goal-crash" ? "held-goal-reply" :
            phase == "workflow-template-start" ? "held-template-review" : "summary-entered");
        QElapsedTimer deadline;
        deadline.start();
        const auto limit = phase == "goal-crash" ? 125000 : phase == "workflow-template-start" ? 80000 : 25000;
        while (!QFileInfo::exists(marker) && deadline.elapsed() < limit) {
            if (phase == "goal-crash" && QFileInfo::exists(QDir(directory).filePath("invalid-goal-upstream-reply"))) {
                process.kill();
                process.waitForFinished();
                throw std::runtime_error("local model did not produce the expected controlled goal reply");
            }
            verify(!process.waitForFinished(25), "installed host exited before the controlled interruption");
        }
        process.kill();
        verify(process.waitForFinished(5000) && QFileInfo::exists(marker) &&
               process.exitStatus() == QProcess::CrashExit, "did not interrupt the held model reply in the installed host");
        return;
    }
    const bool liveModel = phase.startsWith("live") || phase == "workflow-retry" || phase == "workflow-template-resume" ||
                           phase == "workflow-template-schedule-create" || phase == "workflow-template-schedule-deliver" || phase == "scheduled-deliver" ||
                           phase == "team-text-completed" || phase.startsWith("team-retirement-") ||
                           phase.startsWith("recurring-") ||
                           phase == "run-media-preview" || phase == "image-attach";
    const auto timeout = phase == "live-agent-workspace-query" ? 415000 :
        (phase == "live-agent-workspace-search" || phase == "live-agent-workspace-read" || phase == "live-read-artifact-reuse" ||
         phase == "reopen-read-artifact-reuse" ||
         phase == "live-agent-workspace-artifact") ? 235000 : phase.startsWith("goal-") ? 155000 :
        phase == "reminder-management" ? 220000 : phase == "image-attach" || phase.startsWith("image-reuse-") ? 175000 :
        phase.startsWith("auto-compaction-") ? 210000 : phase == "auto-title-live" ? 100000 :
        (phase == "run-workspace-review" || phase.startsWith("workspace-search-skill-")) ? 145000 : (liveModel ? 105000 : 30000);
    if (!process.waitForFinished(timeout)) {
        process.kill();
        process.waitForFinished();
        throw std::runtime_error("installed integration test process exceeded its deadline");
    }
    verify(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
        "installed integration test process failed");
}

void stageRuntime(const QString& source, const QString& destination)
{
    const QDir input(source);
    const QDir output(destination);
    verify(QFileInfo(input.absoluteFilePath(QStringLiteral("workbench.exe"))).isFile(),
        "Loom installed runtime directory does not contain workbench.exe");
    QDirIterator files(source, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        const auto copy = output.absoluteFilePath(input.relativeFilePath(path));
        verify(output.mkpath(QFileInfo(copy).absolutePath()) && QFile::copy(path, copy),
            "failed to stage private release copy");
    }
    // The product loader searches the application's directory for its shared
    // SDK libraries. The probe runs alongside the unmodified release binary.
    const auto executable = QCoreApplication::applicationFilePath();
    verify(QFile::copy(executable, output.absoluteFilePath(QFileInfo(executable).fileName())),
        "failed to stage integration probe");
}
} // namespace

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("LoomAiIntegration"));
    QStandardPaths::setTestModeEnabled(true);
    try {
        auto arguments = app.arguments().mid(1);
        if (arguments.size() == 9 && arguments[6].startsWith("default-history-") && arguments.last().startsWith("--workspace="))
            arguments.removeLast();
        verify(arguments.size() == 6 || arguments.size() == 7 || arguments.size() == 8,
            "usage: loom_ai_installed_test runtime llm agent harness materials evidence [mode [trial-directory]]");
        const Inputs input{arguments[0], arguments[1], arguments[2], arguments[3], arguments[4], arguments[5]};
        if (arguments.size() <= 7) {
            const auto live = arguments.size() == 7 ? arguments.takeLast() : QString{};
            const QStringList workflowPhases{"live-workflow","workflow-deny","workflow-crash","workflow-unknown","workflow-retry"};
            const QStringList scheduledPhases{"scheduled-init", "scheduled-create", "scheduled-deliver", "scheduled-reopen",
                                              "recurring-create", "recurring-first", "recurring-second", "recurring-reopen"};
            const QStringList goalPhases{"goal-legacy", "goal-complete", "goal-crash", "goal-inspect", "goal-resume",
                                         "goal-control-start", "goal-control-inspect", "goal-control-resume",
                                         "goal-workspace-search-approve", "goal-workspace-search-deny", "goal-workspace-search-revoke",
                                         "goal-workspace-search-inspect", "goal-workspace-search-resume", "goal-workspace-search-move"};
            const QStringList workspaceSkillPhases{"workspace-search-skill-approve", "workspace-search-skill-truncated", "workspace-search-skill-deny",
                "workspace-search-skill-inspect", "workspace-search-skill-standalone", "workspace-search-skill-legacy"};
            const QStringList compactionPhases{"auto-compaction-seed", "auto-compaction-reopen", "auto-compaction-reuse",
                                               "auto-compaction-cancel", "auto-compaction-incremental"};
            const QStringList titlePhases{"auto-title-seed", "auto-title-live", "auto-title-reopen"};
            const QStringList indexedHistoryPhases{"indexed-history-init", "indexed-history-search",
                                                   "indexed-history-reopen", "indexed-history-disabled"};
            const QStringList catalogPhases{"session-catalog-init", "session-catalog-organize",
                                            "session-catalog-reopen", "session-catalog-move"};
            const QStringList orderPhases{"session-order-init", "session-order-arrange",
                                          "session-order-reopen", "session-order-reset"};
            const QStringList pdfPhases{"report-pdf-init", "report-pdf-export", "report-pdf-reopen"};
            const QStringList diagnosticPhases{"diagnostic-codes-init", "diagnostic-codes-live", "diagnostic-codes-reopen",
                                                "diagnostic-codes-no-output"};
            const QStringList planReviewPhases{"plan-review-init", "plan-review-draft", "plan-review-decide", "plan-review-reopen"};
            const QStringList userQuestionPhases{"user-question-init", "user-question-draft", "user-question-resolve", "user-question-reopen"};
            const QStringList workflowTemplatePhases{"workflow-template-init", "workflow-template-start", "workflow-template-resume",
                "workflow-template-cancel", "workflow-template-reopen", "workflow-template-standalone", "workflow-template-schedule-init",
                "workflow-template-schedule-create", "workflow-template-schedule-deliver", "workflow-template-schedule-reopen"};
            const QStringList teamTextPhases{"team-text-init", "team-text-completed", "team-text-failure", "team-text-cancel",
                                             "team-text-reopen", "team-text-standalone", "team-text-partial",
                                             "team-text-results-upgrade", "team-text-results-legacy-agent",
                                             "team-text-results-remove-agent", "team-text-results-standalone",
                                             "team-text-progress-complete", "team-text-progress-cancel",
                                             "team-text-progress-reopen", "team-text-progress-retire"};
#ifdef LOOM_AI_TEST_TEAM_RETIREMENT
            const QStringList teamRetirementPhases{"team-retirement-init", "team-retirement-stop", "team-retirement-agent",
                                                   "team-retirement-llm", "team-retirement-reopen"};
#else
            const QStringList teamRetirementPhases;
#endif
            const QStringList directoryReferencePhases{"directory-reference-init", "directory-reference-reopen",
                                                       "directory-reference-replaced-root"};
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
            const QStringList agentContextPhases{"agent-context-measured", "agent-context-fallback"};
#else
            const QStringList agentContextPhases;
#endif
            const QStringList imageReusePhases{"image-reuse-init", "image-reuse-send", "image-reuse-reopen",
                                               "image-reuse-archived", "image-reuse-tamper"};
            const QStringList reminderPhases{"reminder-init", "reminder-init-other", "reminder-create", "reminder-check-other",
                                            "reminder-deliver", "reminder-reopen", "calendar-old", "calendar-create",
                                            "calendar-reopen", "calendar-deliver", "calendar-final", "reminder-init-management",
                                            "reminder-management", "reminder-management-reopen", "reminder-management-legacy"};
            const QStringList artifactPhases{"live-agent-workspace-artifact", "reopen-agent-workspace-artifact",
                                             "legacy-agent-workspace-artifact", "restore-agent-workspace-artifact"};
            verify(live.isEmpty() || compactionPhases.contains(live) || titlePhases.contains(live) || indexedHistoryPhases.contains(live) ||
                catalogPhases.contains(live) || orderPhases.contains(live) || directoryReferencePhases.contains(live) ||
                agentContextPhases.contains(live) || imageReusePhases.contains(live) || pdfPhases.contains(live) ||
                diagnosticPhases.contains(live) || planReviewPhases.contains(live) || userQuestionPhases.contains(live) || workflowTemplatePhases.contains(live) ||
                teamTextPhases.contains(live) || teamRetirementPhases.contains(live) ||
                artifactPhases.contains(live) || workflowPhases.contains(live) || scheduledPhases.contains(live) || reminderPhases.contains(live) || goalPhases.contains(live) ||
                workspaceSkillPhases.contains(live) || live == "upgrade" || live == "live-files" ||
                live == "live-file-search" || live == "live-workspace-review" || live == "live-delegation" ||
                live == "live-skills" || live == "live-skill-routing" || live == "live-media-preview" ||
                live == "live-agent-workspace-search" || live == "legacy-agent-workspace-search" ||
                live == "live-agent-workspace-query" || live == "live-agent-workspace-read" ||
                live == "live-read-artifact-reuse" || live == "reopen-read-artifact-reuse" ||
                live == "workspace-query-upgrade" || live == "default-history" || live == "image-attach" ||
                live == QStringLiteral("live") || live == QStringLiteral("live-tool")
                || live == QStringLiteral("live-plan") || live == QStringLiteral("live-summary") || live == QStringLiteral("live-catalog"),
                "unknown optional integration mode");
            verify(QDir().mkpath(input.evidence), "cannot create screenshot directory");
            QTemporaryDir runtimeCopy;
            QTemporaryDir trial;
            QTemporaryDir reverse;
            verify(runtimeCopy.isValid() && trial.isValid() && reverse.isValid(),
                "cannot allocate isolated workspaces");
            stageRuntime(input.runtime, runtimeCopy.path());
            arguments[0] = runtimeCopy.path();
            if (live == "default-history") {
                QCoreApplication::setApplicationName(QStringLiteral("LoomAiIntegration-") + QFileInfo(trial.path()).fileName());
                child(arguments, "default-history-seed-first", trial.path());
                const auto first = defaultHistoryDatabases();
                verify(first.size() == 1, "the first workspace did not use one app-local SQLite history");
                child(arguments, "default-history-seed-second", trial.path());
                const auto both = defaultHistoryDatabases();
                verify(both.size() == 2 && both.contains(first.front()), "separate workspaces shared the default SQLite history");
                child(arguments, "default-history-reopen-first", trial.path());
                child(arguments, "default-history-reopen-second", trial.path());
                child(arguments, "default-history-set-explicit", trial.path());
                child(arguments, "default-history-reopen-explicit", trial.path());
                verify(defaultHistoryDatabases() == both, "reopening or configuring an explicit directory changed the two default history locations");
                return 0;
            }
            if (live == "workspace-query-upgrade") {
                const auto shared = qEnvironmentVariable("LOOM_AI_QUERY_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated workspace pattern trial");
                child(arguments, live, shared);
                child(arguments, "workspace-query-run", shared);
                child(arguments, "workspace-query-reopen", shared);
                return 0;
            }
            if (goalPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_GOAL_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated conversation goal trial");
                child(arguments, live, shared);
                return 0;
            }
            if (workspaceSkillPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_WORKSPACE_SEARCH_SKILL_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated workspace search skill trial");
                child(arguments, live, shared);
                return 0;
            }
            if (compactionPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_AUTO_COMPACTION_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated automatic compaction trial");
                child(arguments, live, shared);
                return 0;
            }
            if (titlePhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_AUTO_TITLE_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated automatic title trial");
                child(arguments, live, shared);
                return 0;
            }
            if (indexedHistoryPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_INDEXED_HISTORY_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated indexed history trial");
                child(arguments, live, shared);
                return 0;
            }
            if (catalogPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_SESSION_CATALOG_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated session catalog trial");
                child(arguments, live, shared);
                return 0;
            }
            if (orderPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_SESSION_ORDER_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated session order trial");
                child(arguments, live, shared);
                return 0;
            }
            if (pdfPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_REPORT_PDF_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated report PDF trial");
                child(arguments, live, shared);
                return 0;
            }
            if (diagnosticPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_DIAGNOSTIC_CODES_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated diagnostic codes trial");
                child(arguments, live, shared);
                return 0;
            }
            if (planReviewPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_PLAN_REVIEW_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated plan review trial");
                child(arguments, live, shared);
                return 0;
            }
            if (userQuestionPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_USER_QUESTION_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated user question trial");
                child(arguments, live, shared);
                return 0;
            }
            if (workflowTemplatePhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_WORKFLOW_TEMPLATE_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated workflow template trial");
                child(arguments, live, shared);
                return 0;
            }
            if (directoryReferencePhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_DIRECTORY_REFERENCE_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated directory-reference trial");
                child(arguments, live, shared);
                return 0;
            }
            if (agentContextPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_AGENT_CONTEXT_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated Agent context trial");
                child(arguments, live, shared);
                return 0;
            }
            if (live == "live-media-preview") {
                const auto shared = qEnvironmentVariable("LOOM_AI_MEDIA_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated media preview trial");
                child(arguments, live, shared);
                child(arguments, "run-media-preview", shared);
                child(arguments, "reopen-media-preview", shared);
                return 0;
            }
            if (live == "image-attach") {
                const auto shared = qEnvironmentVariable("LOOM_AI_IMAGE_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated image attachment trial");
                child(arguments, live, shared);
                child(arguments, "image-reopen", shared);
                return 0;
            }
            if (imageReusePhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_IMAGE_REUSE_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated image-reuse trial");
                child(arguments, live, shared);
                return 0;
            }
            if (live.endsWith("-agent-workspace-search")) {
                const auto shared = qEnvironmentVariable("LOOM_AI_AGENT_WORKSPACE_SEARCH_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated Agent workspace search trial");
                child(arguments, live, shared);
                if (live == "live-agent-workspace-search") child(arguments, "reopen-agent-workspace-search", shared);
                return 0;
            }
            if (live == "live-agent-workspace-query") {
                const auto shared = qEnvironmentVariable("LOOM_AI_AGENT_WORKSPACE_QUERY_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated Agent workspace query trial");
                child(arguments, live, shared);
                child(arguments, "reopen-agent-workspace-query", shared);
                return 0;
            }
            if (artifactPhases.contains(live)) {
                const auto shared = qEnvironmentVariable("LOOM_AI_ARTIFACT_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated workspace artifact trial");
                if (live.startsWith("legacy-") || live.startsWith("restore-")) child(arguments, "stage-" + live, shared);
                child(arguments, live, shared);
                return 0;
            }
            if (live == "live-agent-workspace-read") {
                const auto shared = qEnvironmentVariable("LOOM_AI_AGENT_WORKSPACE_READ_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated Agent workspace read trial");
                child(arguments, live, shared);
                child(arguments, "reopen-agent-workspace-read", shared);
                return 0;
            }
            if (live.endsWith("-read-artifact-reuse")) {
                const auto shared = qEnvironmentVariable("LOOM_AI_READ_ARTIFACT_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated read artifact reuse trial");
                child(arguments, live, shared);
                return 0;
            }
            if (live == "live-workspace-review") {
                const auto shared = qEnvironmentVariable("LOOM_AI_WORKSPACE_REVIEW_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated workspace review trial");
                child(arguments, live, shared);
                child(arguments, "run-workspace-review", shared);
                child(arguments, "reopen-workspace-review", shared);
                return 0;
            }
            if (live == "live-delegation" || live == "live-skills" || live == "live-skill-routing") {
                const auto shared = qEnvironmentVariable(live == "live-delegation" ? "LOOM_AI_DELEGATION_TRIAL" : "LOOM_AI_SKILL_TRIAL");
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated model trial");
                child(arguments, live, shared);
                child(arguments, "reopen-" + live.mid(5), shared);
                return 0;
            }
            if (live == "upgrade") {
                const QDir earlier(qEnvironmentVariable("LOOM_AI_TEST_PRIOR_PACKAGES"));
                verify(earlier.isAbsolute() && earlier.exists(), "missing earlier package set");
                auto previous = arguments;
                previous[1] = earlier.filePath("loom_ai_llm.pluginpkg");
                previous[2] = earlier.filePath("loom_ai_agent.pluginpkg");
                previous[3] = earlier.filePath("loom_ai_harness.pluginpkg");
                child(previous, "upgrade-seed", trial.path());
                child(arguments, "upgrade-install", trial.path());
                child(arguments, "upgrade-reopen", trial.path());
                return 0;
            }
            if (teamTextPhases.contains(live) || teamRetirementPhases.contains(live)) {
                const auto environment = teamRetirementPhases.contains(live) ? "LOOM_AI_TEAM_RETIREMENT_TRIAL" : "LOOM_AI_TEAM_TEXT_TRIAL";
                const auto shared = qEnvironmentVariable(environment);
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated team text trial");
                child(arguments, live, shared);
                return 0;
            }
            if (live.startsWith("workflow-") || reminderPhases.contains(live) || scheduledPhases.contains(live)) {
                const auto environment = scheduledPhases.contains(live) ? "LOOM_AI_SCHEDULED_TRIAL" :
                    reminderPhases.contains(live) ? "LOOM_AI_REMINDER_TRIAL" : "LOOM_AI_WORKFLOW_TRIAL";
                const auto shared = qEnvironmentVariable(environment);
                verify(QDir::isAbsolutePath(shared) && QDir(shared).exists(), "missing isolated installation trial");
                child(arguments, live, shared);
                return 0;
            }
            if (!live.isEmpty()) {
                child(arguments, live, trial.path());
                if (live == "live-workflow") child(arguments, "reopen-workflow", trial.path());
                if (live == "live-files") child(arguments, "reopen-files", trial.path());
                if (live == "live-file-search") child(arguments, "reopen-file-search", trial.path());
                if (live == QStringLiteral("live-catalog")) child(arguments, QStringLiteral("reopen-catalog"), trial.path());
                if (live == QStringLiteral("live-plan")) child(arguments, QStringLiteral("reopen-plan"), trial.path());
                if (live == QStringLiteral("live-summary")) child(arguments, QStringLiteral("reopen-summary"), trial.path());
                return 0;
            }
            child(arguments, QStringLiteral("forward"), trial.path());
            child(arguments, QStringLiteral("reopen"), trial.path());
            child(arguments, QStringLiteral("reverse"), reverse.path());
            return 0;
        }
        const auto& phase = arguments[6];
        const auto root = QFileInfo(arguments[7]).absoluteFilePath();
        QCoreApplication::setApplicationName(QStringLiteral("LoomAiIntegration-") + QFileInfo(root).fileName());
        QCoreApplication::addLibraryPath(input.runtime);
        // Qt's offscreen platform does not discover the Windows font collection.
        const auto font = QFontDatabase::addApplicationFont(
            QDir(qEnvironmentVariable("WINDIR")).absoluteFilePath(QStringLiteral("Fonts/msyh.ttc")));
        verify(font != -1 && !QFontDatabase::applicationFontFamilies(font).isEmpty(),
            "could not load the installed Chinese UI font for screenshot evidence");
        app.setFont(QFont(QFontDatabase::applicationFontFamilies(font).first()));
        QLibrary uiRuntime(QDir(input.runtime).absoluteFilePath(QStringLiteral("plugin_runtime_ui.dll")));
        uiRuntime.setLoadHints(QLibrary::PreventUnloadHint);
        if (!uiRuntime.load()) throw std::runtime_error(uiRuntime.errorString().toStdString());
        if (phase.startsWith("default-history-")) exerciseDefaultHistory(input, root, phase);
        else if (phase == QStringLiteral("forward")) exerciseForward(input, root);
        else if (phase == "upgrade-seed" || phase == "upgrade-install" || phase == "upgrade-reopen")
            exerciseUpgrade(input, root, phase);
        else if (phase == QStringLiteral("reopen")) exerciseReopen(input, root);
        else if (phase == QStringLiteral("reverse")) exerciseReverse(input, root);
        else if (phase == QStringLiteral("live")) exerciseLive(input, root);
        else if (phase == "image-attach" || phase == "image-reopen") exerciseImages(input, root, phase == "image-reopen");
        else if (phase.startsWith("image-reuse-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "image-reuse-init") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledHistoryImageReuse(host, root, input.evidence, phase);
            host.close();
        }
        else if (phase == QStringLiteral("live-catalog")) exerciseLiveCatalog(input, root, false);
        else if (phase == QStringLiteral("reopen-catalog")) exerciseLiveCatalog(input, root, true);
        else if (phase == "live-delegation" || phase == "reopen-delegation")
            exerciseDelegatedReview(input, root, phase == "reopen-delegation");
        else if (phase.startsWith("reminder-") || phase.startsWith("calendar-")) {
            const QDir trial(root);
            const QDir site(trial.filePath(phase.endsWith("-other") ? "other" : "primary"));
            InstalledHost host(input.runtime, site.filePath("workspace"));
            if (phase.startsWith("reminder-init")) {
                install(host, input.llmPackage, llm);
                if (phase == "reminder-init-management") install(host, input.agentPackage, agent);
                install(host, input.harnessPackage, harness);
                host.configureHistory(prepareHistory(site, "vllm"));
                host.configureEntry("loom.ai.harness", {{"reminderDir", trial.filePath("schedule")}});
            }
            host.showChat();
            if (phase.startsWith("calendar-")) {
                exerciseInstalledCalendar(host, root, input.evidence, phase);
                if (phase == "calendar-old") {
                    const auto prior = host.installed(harness);
                    const auto hash = host.install(input.harnessPackage, harness);
                    verify(hash != prior.packageHash && QVersionNumber::fromString(host.installed(harness).version) >
                        QVersionNumber::fromString(prior.version), "calendar Harness did not replace the previous installed version");
                }
            } else if (phase.startsWith("reminder-management")) {
                exerciseInstalledReminderManagement(host, root, input.evidence, phase);
            } else {
                exerciseInstalledReminders(host, root, input.evidence, phase);
            }
            host.close();
        }
        else if (phase.startsWith("workspace-search-skill-")) {
            const QDir trial(root);
            const auto files = QStringLiteral("org.loom.ai.tool.files");
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "workspace-search-skill-inspect") {
                host.showChat();
            } else {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.showChat();
                waitForDirectOnly(host);
                if (phase == "workspace-search-skill-standalone") {
                    checkUnavailableWorkspaceSearchSkill(host, true);
                    host.close();
                    return 0;
                }
                const bool legacy = phase == "workspace-search-skill-legacy";
                if (!legacy) seedInstalledWorkspaceSearchSkill(host, root);
                install(host, input.harnessPackage, harness);
                install(host, legacy ? qEnvironmentVariable("LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_PRIOR_AGENT") : input.agentPackage, agent);
                until([&] { return host.published<ports::AgentPresetPort>(ports::agentPresetsKey); },
                      "the installed Agent did not expose its ordinary presets");
                if (!legacy) checkUnavailableWorkspaceSearchSkill(host, false);
                install(host, qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), files);
                host.configureEntry("loom.ai.harness", {{"journalDir", trial.filePath("journal")}});
                if (legacy) {
                    until([&] { return host.published<ports::WorkspaceSearchToolPort>(ports::workspaceSearchToolKey); },
                          "the old Agent pairing did not have the ordinary literal search provider");
                    checkUnavailableWorkspaceSearchSkill(host, true);
                    host.close();
                    return 0;
                }
            }
            until([&] { return host.published<ports::AgentPresetPort>(ports::agentPresetsKey); },
                  "the workspace review Agent preset service did not restore");
            until([&] { return host.published<ports::WorkspaceSearchToolPort>(ports::workspaceSearchToolKey); },
                  "the workspace review Harness literal tool did not restore");
            exerciseInstalledWorkspaceSearchSkill(host, root, input.evidence, phase);
            host.close();
        }
        else if (phase.endsWith("-skills") || phase.endsWith("-skill-routing")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase.startsWith("live-")) {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                if (phase == "live-skill-routing") {
                    host.showChat();
                    waitForDirectOnly(host);
                    checkStandaloneSkillRouting(host, root);
                }
                install(host, input.materialPackage, materials);
                install(host, input.harnessPackage, harness);
                install(host, input.agentPackage, agent);
                host.configureEntry("loom.ai.agent", {{"skillsDir", trial.filePath("skills")}});
            }
            if (phase != "live-skill-routing") host.showChat();
            if (phase.endsWith("-skill-routing"))
                exerciseInstalledSkillRouting(host, root, input.evidence, phase.startsWith("reopen-"));
            else
                exerciseInstalledSkills(host, root, input.evidence, phase == "reopen-skills");
            host.close();
        }
        else if (phase.endsWith("-agent-workspace-artifact")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            const auto priorVersion = QStringLiteral("0.7.0");
            if (phase.startsWith("stage-")) {
                // The extension manager selects the reviewed archive now and activates its DLL on the next launch.
                const bool legacy = phase.startsWith("stage-legacy-");
                const auto current = host.installed(harness);
                const auto package = legacy ? qEnvironmentVariable("LOOM_AI_TEST_ARTIFACT_PRIOR_HARNESS") : input.harnessPackage;
                const auto digest = host.install(package, harness);
                const auto selected = host.installed(harness);
                verify(selected.packageHash == digest && selected.packageHash != current.packageHash &&
                       (selected.version == priorVersion) == legacy && (current.version == priorVersion) != legacy,
                       "Harness replacement did not select the expected reviewed release");
                std::cout << harness.toStdString() << ' ' << selected.version.toStdString() << ' ' << digest.toStdString() << '\n';
            } else {
                const bool legacy = phase.startsWith("legacy-");
                if (phase.startsWith("live-")) {
                    install(host, input.llmPackage, llm);
                    host.configureHistory(prepareHistory(trial, "vllm"));
                    host.showChat();
                    waitForDirectOnly(host);
                    install(host, qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), QStringLiteral("org.loom.ai.tool.files"));
                    install(host, input.harnessPackage, harness);
                    host.configureEntry("loom.ai.harness", {{"journalDir", trial.filePath("journal")}});
                    install(host, input.agentPackage, agent);
                }
                until([&] {
                    return host.published<ports::WorkspaceReadToolPort>(ports::workspaceReadToolKey) &&
                           host.published<ports::WorkspaceSearchArtifactPort>(ports::workspaceSearchArtifactKey) != legacy;
                }, "installed Harness capabilities did not match its release");
                verify((host.installed(harness).version == priorVersion) == legacy,
                       "the reopened workspace did not activate the expected Harness release");
                host.showChat();
                exerciseAgentWorkspaceArtifact(host, root, input.evidence, phase);
            }
            host.close();
        }
        else if (phase.endsWith("-agent-workspace-search") || phase.endsWith("-agent-workspace-query") ||
                 phase.endsWith("-agent-workspace-read")) {
            const QDir trial(root);
            const bool reopen = phase.startsWith("reopen-");
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (!reopen) {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.showChat();
                waitForDirectOnly(host);
                if (phase.startsWith("live-") && !phase.endsWith("-agent-workspace-read")) seedAgentWorkspaceSearch(host);
                install(host, qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), QStringLiteral("org.loom.ai.tool.files"));
                const auto harnessPackage = phase.startsWith("legacy-") ? qEnvironmentVariable("LOOM_AI_TEST_SEARCH_PRIOR_HARNESS") : input.harnessPackage;
                install(host, harnessPackage, harness);
                host.configureEntry("loom.ai.harness", {{"journalDir", trial.filePath("journal")}});
                install(host, input.agentPackage, agent);
            } else host.showChat();
            if (phase.endsWith("-agent-workspace-query")) exerciseAgentWorkspaceQuery(host, root, input.evidence, reopen);
            else if (phase.endsWith("-agent-workspace-read")) exerciseAgentWorkspaceRead(host, root, input.evidence, reopen);
            else exerciseAgentWorkspaceSearch(host, root, input.evidence, phase);
            host.close();
        }
        else if (phase.endsWith("-read-artifact-reuse")) {
            const QDir trial(root);
            const auto files = QStringLiteral("org.loom.ai.tool.files");
            const bool reopen = phase == "reopen-read-artifact-reuse";
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (!reopen) {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.showChat();
                waitForDirectOnly(host);
                install(host, qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), files);
                install(host, input.harnessPackage, harness);
                host.configureEntry("loom.ai.harness", {{"journalDir", trial.filePath("journal")}});
                install(host, input.agentPackage, agent);
            } else {
                host.showChat();
                waitForDirectOnly(host);
                verify(host.published<ports::HarnessPort>(ports::harnessKey), "Harness did not reopen the saved artifact store");
                until([&] { return !host.published<ports::WorkspaceFilesPort>(ports::workspaceFilesKey); },
                      "cold local artifact view unexpectedly had a Files provider");
            }
            exerciseReadArtifactReuse(host, root, input.evidence, reopen);
            if (!reopen) {
                host.setEnabled(agent, false);
                host.setEnabled(files, false);
                waitForDirectOnly(host);
            }
            host.close();
        }
        else if (phase.startsWith("workspace-query-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "workspace-query-upgrade") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                install(host, qEnvironmentVariable("LOOM_AI_TEST_QUERY_PRIOR_FILES"), QStringLiteral("org.loom.ai.tool.files"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledWorkspaceQuery(host, root, input.evidence, phase);
            host.close();
        }
        else if (phase == "live-files" || phase == "reopen-files" || phase == "live-file-search" ||
                 phase == "reopen-file-search" || phase.endsWith("-workspace-review") || phase.endsWith("-media-preview")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.absoluteFilePath("workspace"));
            if (phase.startsWith("live-")) {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            const auto files = qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE");
            if (phase.endsWith("media-preview"))
                exerciseInstalledMedia(host, root, input.evidence, phase);
            else if (phase.endsWith("workspace-review"))
                exerciseInstalledWorkspaceReview(host, root, input.evidence, phase);
            else if (phase.endsWith("file-search"))
                exerciseInstalledFileSearch(host, files, qEnvironmentVariable("LOOM_AI_TEST_PRIOR_FILES"),
                                             qEnvironmentVariable("LOOM_AI_FILE_SEARCH_FIXTURE"), input.evidence,
                                             phase == "reopen-file-search");
            else
                exerciseInstalledFiles(host, files, root, input.evidence, phase == "reopen-files");
            host.close();
        } else if (phase == QStringLiteral("live-tool")) exerciseLiveTool(input, root);
        else if (phase.startsWith("goal-workspace-search-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase != "goal-workspace-search-inspect" && phase != "goal-workspace-search-resume") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.showChat();
                waitForDirectOnly(host);
                seedInstalledGoalWorkspaceSearch(host);
                install(host, qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), QStringLiteral("org.loom.ai.tool.files"));
                install(host, input.harnessPackage, harness);
                host.configureEntry("loom.ai.harness", {{"journalDir", trial.filePath("journal")}});
                install(host, input.agentPackage, agent);
            } else host.showChat();
            until([&] { return host.published<ports::GoalWorkspaceSearchModelPort>(ports::goalWorkspaceSearchModelKey) &&
                                host.published<ports::GoalWorkspaceSearchRoundPort>(ports::goalWorkspaceSearchRoundKey) &&
                                host.published<ports::WorkspaceSearchToolPort>(ports::workspaceSearchToolKey); },
                  "the installed LLM, Agent, Harness and Files did not expose the goal search route");
            exerciseInstalledGoalWorkspaceSearch(host, root, input.evidence, phase);
            host.close();
        }
        else if (phase.startsWith("goal-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            const bool usesControl = phase.startsWith("goal-control-");
            if (phase == "goal-complete" || phase == "goal-crash" || phase == "goal-legacy" || phase == "goal-control-start") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                if (phase == "goal-legacy") install(host, qEnvironmentVariable("LOOM_AI_TEST_GOAL_PRIOR_AGENT"), agent);
                host.showChat();
                waitForDirectOnly(host);
                verify(!host.published<ports::GoalRoundPort>(ports::goalRoundKey) &&
                       !host.published<ports::GoalControlRoundPort>(ports::goalControlRoundKey),
                       "standalone LLM or pre-goal Agent published a goal round executor");
                seedInstalledGoal(host);
                if (phase == "goal-legacy") {
                    host.close();
                    return 0;
                }
                install(host, input.agentPackage, agent);
            } else host.showChat();
            until([&] { return host.published<ports::GoalRoundPort>(ports::goalRoundKey); },
                  "installed Agent did not publish the legacy goal round executor");
            if (usesControl) {
                until([&] { return host.published<ports::GoalControlModelPort>(ports::goalControlModelKey) &&
                                    host.published<ports::GoalControlRoundPort>(ports::goalControlRoundKey); },
                      "installed LLM and Agent did not connect the optional goal control ports");
                exerciseInstalledGoalControl(host, root, input.evidence, phase);
            } else {
                verify(!host.published<ports::GoalControlRoundPort>(ports::goalControlRoundKey),
                       "legacy work-round fixture requires an Agent without goal control");
                exerciseInstalledGoal(host, root, input.evidence, phase);
            }
            host.close();
        }
        else if (phase.startsWith("scheduled-")) exerciseScheduledWorkflow(input, root, phase);
        else if (phase.startsWith("recurring-")) exerciseRecurringWorkflow(input, root, phase);
        else if (phase == "live-workflow" || phase == "reopen-workflow" || phase == "workflow-deny" ||
                 phase == "workflow-crash" || phase == "workflow-unknown" || phase == "workflow-retry")
            exerciseWorkflow(input, root, phase);
        else if (phase == QStringLiteral("live-plan")) exerciseLivePlan(input, root);
        else if (phase == QStringLiteral("reopen-plan")) exercisePlanReopen(input, root);
        else if (phase.startsWith("auto-compaction-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "auto-compaction-seed") {
                install(host, input.llmPackage, llm);
                verify(QVersionNumber::fromString(host.installed(llm).version) >= QVersionNumber(0, 21, 0),
                    "automatic compaction requires LLM 0.21.0 or later");
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledAutoCompaction(host, root, phase);
            host.close();
        }
        else if (phase.startsWith("auto-title-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase != "auto-title-reopen") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledAutoTitle(host, root, phase);
            host.close();
        }
        else if (phase.startsWith("indexed-history-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "indexed-history-init") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledIndexedHistory(host, phase);
            host.close();
        }
        else if (phase.startsWith("session-catalog-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "session-catalog-init") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledSessionCatalog(host, phase);
            host.close();
        }
        else if (phase.startsWith("session-order-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "session-order-init") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledSessionOrder(host, phase);
            host.close();
        }
        else if (phase.startsWith("report-pdf-")) {
            QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "report-pdf-init") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            if (phase != "report-pdf-init")
                exerciseInstalledReportPdf(host, trial, QDir(input.evidence), phase == "report-pdf-reopen");
            host.close();
        }
        else if (phase.startsWith("diagnostic-codes-")) {
            const QDir trial(root);
            const bool initialize = phase == "diagnostic-codes-init";
            const bool withoutOutput = phase == "diagnostic-codes-no-output";
            if (withoutOutput) QCoreApplication::setApplicationName(QCoreApplication::applicationName() + "-without-output");
            const QDir site(withoutOutput ? trial.filePath("without-output") : trial.path());
            using Output = InstalledHost::OutputSupport;
            InstalledHost host(input.runtime, site.filePath("workspace"),
                               withoutOutput ? Output::Unavailable : initialize ? Output::Live : Output::Archived);
            if (initialize || withoutOutput) {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(site, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            if (withoutOutput) exerciseInstalledDiagnosticCodesWithoutOutput(host);
            else if (!initialize) exerciseInstalledDiagnosticCodes(host, trial, phase == "diagnostic-codes-reopen");
            host.close();
        }
        else if (phase.startsWith("plan-review-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "plan-review-init") {
                install(host, input.agentPackage, agent);
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            if (phase != "plan-review-init") exerciseInstalledPlanReview(host, phase, input.evidence);
            host.close();
        }
        else if (phase.startsWith("user-question-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "user-question-init") {
                install(host, input.agentPackage, agent);
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.configureEntry("loom.ai.agent", {{"questionJournalDir", trial.absoluteFilePath("agent-questions")}});
            }
            host.showChat();
            if (phase != "user-question-init") exerciseInstalledUserQuestion(host, phase, input.evidence);
            host.close();
        }
        else if (phase.startsWith("team-text-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "team-text-init") {
                install(host, input.agentPackage, agent);
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.configureEntry("loom.ai.agent", {{"workflowDir", trial.filePath("agent-workflows")}});
            } else if (phase == "team-text-results-upgrade") {
                const auto prior = host.installed(llm);
                install(host, input.llmPackage, llm);
                const auto current = host.installed(llm);
                verify(prior.version == QStringLiteral("0.46.0") && prior.packageHash != current.packageHash &&
                       QVersionNumber::fromString(current.version) > QVersionNumber::fromString(prior.version),
                       "the reviewed installation did not upgrade the released LLM in its original workspace");
            } else if (phase == "team-text-results-remove-agent") {
                host.setEnabled(agent, false);
                host.remove(agent, true);
                until([&] { return !host.hasExtension(agent) && !host.published<ports::AgentPort>(ports::agentKey); },
                      "Agent uninstall did not remove its package, workspace reference and service");
            }
            if (phase == "team-text-reopen") host.setEnabled(agent, false);
            if (phase == "team-text-progress-reopen") host.setEnabled(agent, true);
            if (phase != "team-text-results-upgrade" && phase != "team-text-results-remove-agent") {
                host.showChat();
                if (phase == "team-text-results-standalone" || phase == "team-text-standalone") {
                    if (phase == "team-text-results-standalone")
                        verify(!host.hasExtension(agent), "the Agent package or workspace reference returned after cold start");
                    waitForDirectOnly(host);
                }
                if (phase != "team-text-init") exerciseInstalledTeamText(host, phase, root, input.evidence);
            }
            host.close();
        }
#ifdef LOOM_AI_TEST_TEAM_RETIREMENT
        else if (phase.startsWith("team-retirement-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "team-retirement-init") {
                install(host, input.agentPackage, agent);
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.configureEntry("loom.ai.agent", {{"workflowDir", trial.filePath("agent-workflows")}});
            }
            host.showChat();
            if (phase != "team-retirement-init") exerciseInstalledTeamRetirement(host, phase, root, input.evidence);
            host.close();
        }
#endif
        else if (phase.startsWith("workflow-template-schedule-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "workflow-template-schedule-init") {
                install(host, input.agentPackage, agent);
                install(host, input.harnessPackage, harness);
                host.configureEntry("loom.ai.harness", {{"journalDir", trial.absoluteFilePath("journal")}});
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.configureEntry("loom.ai.agent", {{"workflowDir", trial.absoluteFilePath("agent-workflows")}});
                host.showChat();
            } else exerciseInstalledWorkflowSchedule(host, phase, input.evidence);
            host.close();
        }
        else if (phase.startsWith("workflow-template-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "workflow-template-init") {
                install(host, input.agentPackage, agent);
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
                host.configureEntry("loom.ai.agent", {{"workflowDir", trial.absoluteFilePath("agent-workflows")}});
            }
            if (phase == "workflow-template-reopen" || phase == "workflow-template-standalone") host.setEnabled(agent, false);
            host.showChat();
            if (phase != "workflow-template-init") exerciseInstalledWorkflowTemplate(host, phase, input.evidence);
            host.close();
        }
        else if (phase.startsWith("directory-reference-")) {
            const QDir trial(root);
            InstalledHost host(input.runtime, trial.filePath("workspace"));
            if (phase == "directory-reference-init") {
                install(host, input.llmPackage, llm);
                host.configureHistory(prepareHistory(trial, "vllm"));
            }
            host.showChat();
            waitForDirectOnly(host);
            exerciseInstalledDirectoryReference(host, qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"),
                                                root, input.evidence, phase);
            host.close();
        }
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
        else if (phase.startsWith("agent-context-")) {
            const bool fallback = phase == "agent-context-fallback";
            const QDir site(QDir(root).filePath(fallback ? "fallback" : "measured"));
            InstalledHost host(input.runtime, site.filePath("workspace"));
            install(host, input.llmPackage, llm);
            if (!fallback) install(host, input.materialPackage, materials);
            host.configureHistory(prepareHistory(site, fallback ? "replay" : "vllm"));
            host.showChat();
            exerciseInstalledAgentContext(host, site.filePath("agent-context-fixture.md"), fallback);
            host.close();
        }
#endif
        else if (phase == QStringLiteral("live-summary")) exerciseLiveSummary(input, root);
        else if (phase == QStringLiteral("reopen-summary")) exerciseSummaryReopen(input, root);
        else throw std::runtime_error("unknown integration phase");
        std::cout << phase.toStdString() << " passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
