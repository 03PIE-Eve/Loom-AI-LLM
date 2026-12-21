#include "../installed_host.hpp"
#include "p2_cases.hpp"
#include <loom_ai/ports.hpp>
#ifdef LOOM_AI_TEST_WORKSPACE_QUERY
#include "workspace_query_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_RETIREMENT
#include "retirement_cases.hpp"
#endif
#if defined(LOOM_AI_TEST_AUTO_PREFIX) || defined(LOOM_AI_TEST_AGENT_CONTEXT)
#include "context_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_SKILL_MENU
#include "skill_menu_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_DIAGNOSTICS
#include "diagnostics_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_WORKFLOW_RECOVERY
#include "workflow_recovery_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_SEARCH_RETENTION
#include "search_retention_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_WORKSPACE_REVIEW
#include "workspace_review_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_REFERENCES
#include "references_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_SEARCH_SKILL
#include "search_skill_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_GOAL_SEARCH
#include "goal_search_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_PERIODIC
#include "periodic_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_RETRY
#include "retry_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_PACKAGE_UPGRADE
#include "package_upgrade_cases.hpp"
#endif
#if defined(LOOM_AI_TEST_LOCAL_CATALOG) || defined(LOOM_AI_TEST_SESSION_CATALOG)
#include "local_catalog_cases.hpp"
#endif
#if defined(LOOM_AI_TEST_HISTORY) || defined(LOOM_AI_TEST_IMAGES)
#include "attachment_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_FEATURES
#include "feature_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_READ_ARTIFACT
#include "read_artifact_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_FILE_PANEL
#include "file_panel_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_PLAN_REVIEW
#include "plan_review_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_LIFECYCLE
#include "lifecycle_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_GOALS
#include "goal_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_REMINDERS
#include "reminder_cases.hpp"
#endif
#ifdef LOOM_AI_TEST_SCHEDULES
#include "schedule_cases.hpp"
#endif
#include <loom_ai/gateway.hpp>
#include <QApplication>
#include <QAbstractButton>
#include <QDir>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLibrary>
#include <QPlainTextEdit>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QToolButton>
#include <iostream>

namespace {
template<class T>
T* visible(const char* name)
{
    for (auto* top : QApplication::topLevelWidgets()) {
        for (auto* child : top->findChildren<T*>(QString::fromLatin1(name)))
            if (child->isVisible()) return child;
    }
    return nullptr;
}

void click(const char* name)
{
    QAbstractButton* control = nullptr;
    until([&] { control = visible<QAbstractButton>(name); return control && control->isEnabled(); }, name);
    control->click();
}

/** @brief 测试真实回环模型。最小安装仅执行直接问答，不挂载增强模块。 */
void liveQuestion(InstalledHost& host, QString model, const QDir& packages, const QDir& workspace,
                  bool minimal, quint16 auditPort = 0)
{
    openInstalledModelSettings();
    visible<QLineEdit>("LoomAiEndpoint")->setText(auditPort ? loopbackEndpoint(auditPort) : loopbackEndpoint());
    visible<QLineEdit>("LoomAiModelId")->setText(model);
    click("LoomAiSaveModel");
    until([] { return !visible<QLineEdit>("LoomAiModelId"); }, "model settings did not save");
    const auto ask = [](QString question, int replies) {
        auto* composer = visible<QPlainTextEdit>("LoomAiComposer");
        verify(composer && composer->isEnabled(), "start composer is disabled");
        composer->setPlainText(question);
        click("LoomAiSend");
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            int count = 0;
            for (auto* top : QApplication::topLevelWidgets()) {
                for (auto* reply : top->findChildren<QTextBrowser*>("LoomAiReply"))
                    if (reply->isVisible() && !reply->toPlainText().trimmed().isEmpty()) ++count;
            }
            return count >= replies && !visible<QAbstractButton>("LoomAiStop");
        }, "local model did not reply", 75000);
        std::cout << "Local model reply " << replies << " displayed.\n" << std::flush;
    };
    ask("仅回复数字 42。", 1);
    click("PluginRuntimeStartPageDrawer");
    until([&] { return !host.chat(); }, "expanded list did not hide chat");
    host.showChat();
    ask("请再重复一次刚才的数字。", 2);
    if (auditPort) return;
    host.capture(QDir::current().filePath("start-live.png"));
#ifdef LOOM_AI_TEST_LIFECYCLE
    exerciseLifecycle(host, minimal);
#endif
    if (minimal) return;
#if defined(LOOM_AI_TEST_HISTORY) || defined(LOOM_AI_TEST_IMAGES)
    exerciseAttachments(host);
#endif
#ifdef LOOM_AI_TEST_REQUIRE_AGENT
    verify(packages.exists("loom_ai_agent.pluginpkg"), "enhanced testing requires the Agent package");
#endif
    if (!packages.exists("loom_ai_agent.pluginpkg")) return;
    verify(!installedAgentMode().offered, "Agent available without a provider");
    const bool tools = packages.exists("loom_ai_tool_files.pluginpkg");
    if (tools) {
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
    }
    host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
    host.installed("org.loom.ai.harness");
    host.showChat();
    if (!tools) {
        using namespace loom_ai::ports;
        verify(!host.hasExtension("org.loom.ai.tool.materials") && host.filesDetached(),
               "unexpected tool providers in six-package installation");
        checked(host.service<HarnessPort>({harnessKey}).withService([](HarnessPort& service) {
            verify(service.tools().isEmpty(), "unavailable materials exposed to analysis");
        }));
    }
    switchInstalledAgentMode(true);
    ask("请直接回复数字 43，不使用任何工具。", 3);
    host.capture(QDir::current().filePath("start-agent.png"));
#ifdef LOOM_AI_TEST_FEATURES
    exerciseFeatures(host, packages);
#endif
#ifdef LOOM_AI_TEST_READ_ARTIFACT
    exerciseReadArtifact(host);
#endif
#ifdef LOOM_AI_TEST_REMINDERS
    exerciseReminders(host);
#endif
#ifdef LOOM_AI_TEST_SCHEDULES
    exerciseSchedules(host);
#endif
#ifdef LOOM_AI_TEST_GOALS
    exerciseGoals(host, workspace);
#endif
    switchInstalledAgentMode(false);
    host.setEnabled("org.loom.ai.harness", false);
    until([] { return !installedAgentMode().offered; }, "invalid agent mode after losing Harness");
    verify(host.chat() != nullptr, "lost basic chat after disabling Harness");
    if (!tools) ask("只回复数字 44。", 4);
}
}

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("LoomAiIntegration");
    QTemporaryDir trial;
    try {
        auto args = app.arguments();
        const bool minimal = args.last() == "--minimal";
        if (minimal) args.removeLast();
#ifdef LOOM_AI_TEST_DIAGNOSTICS
        // Keep the real desktop workspace argument visible to the installed
        // Session plugin. Only remove it from the test driver's argument list.
        if (args.size() == 8 && args[1].startsWith("--workspace=") && args[4].startsWith("--diagnostics-store-"))
            args.removeAt(1);
#endif
        const auto stage = args.value(3);
        const bool reopening = args.size() == 5 && (stage == "--reopen" || (stage == "--direct-reopen" && minimal));
        std::function<void(InstalledHost&)> audited;
        bool upgrade = false, upgradeReopen = false;
#ifdef LOOM_AI_TEST_PACKAGE_UPGRADE
        const bool bundle = stage == "--bundle" || stage == "--bundle-reopen";
        upgradeReopen = args.size() == 6 && (stage == "--upgrade-reopen" || stage == "--companions-reopen" ||
                                              stage == "--bundle-reopen");
        upgrade = (args.size() == 5 && (stage == "--upgrade" || stage == "--bundle")) || upgradeReopen;
#endif
        if (args.size() == 7) {
            const QDir packages(args[2]), profile(args[6]);
            const auto port = args[5].toUShort();
            if (stage == "--direct-audit") {
                verify(port != 0, "expected a local audit port");
                audited = [=](InstalledHost& host) {
                    installChat(host, packages, true);
                    host.configureHistory(profile.filePath("history"));
                    host.showChat();
                    liveQuestion(host, args[4], packages, profile, true, port);
                };
            }
#ifdef LOOM_AI_TEST_WORKSPACE_QUERY
            if (stage == "--workspace-query" || stage == "--workspace-query-reopen")
                audited = [=](auto& host) { exerciseWorkspaceQuery(host, packages, profile, args[4], port, stage.endsWith("-reopen")); };
#endif
#ifdef LOOM_AI_TEST_RETIREMENT
            if (stage.startsWith("--retire-"))
                audited = [=](auto& host) { exerciseRetirement(host, packages, profile, args[4], port, stage.mid(9)); };
#endif
#ifdef LOOM_AI_TEST_SESSION_CATALOG
            if (stage.startsWith("--session-catalog-")) {
                verifyCatalogTrial(profile.absolutePath());
                audited = [=](auto& host) { exerciseSessionCatalog(host, packages, profile, stage); };
            }
#endif
#ifdef LOOM_AI_TEST_AUTO_PREFIX
            if (stage.startsWith("--auto-prefix-"))
                audited = [=](auto& host) { exerciseContext(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
            if (stage == "--agent-context")
                audited = [=](auto& host) { exerciseContext(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_SKILL_MENU
            if (stage.startsWith("--skill-menu-")) {
                verifySkillTrial(profile.absolutePath());
                audited = [=](auto& host) { exerciseSkillMenu(host, packages, profile, args[4], port, stage); };
            }
#endif
#ifdef LOOM_AI_TEST_DIAGNOSTICS
            if (stage.startsWith("--diagnostics-"))
                audited = [=](auto& host) { exerciseDiagnostics(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_WORKFLOW_RECOVERY
            if (stage.startsWith("--workflow-recovery-"))
                audited = [=](auto& host) { exerciseWorkflowRecovery(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_SEARCH_RETENTION
            if (stage.startsWith("--search-retention-"))
                audited = [=](auto& host) { exerciseSearchRetention(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_WORKSPACE_REVIEW
            if (stage.startsWith("--workspace-review-"))
                audited = [=](auto& host) { exerciseWorkspaceReview(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_REFERENCES
            if (stage.startsWith("--references-"))
                audited = [=](auto& host) { exerciseReferences(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_SEARCH_SKILL
            if (stage.startsWith("--search-skill-"))
                audited = [=](auto& host) { exerciseSearchSkill(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_GOAL_SEARCH
            if (stage.startsWith("--goal-search-") || stage.startsWith("--goal-control-"))
                audited = [=](auto& host) { exerciseGoalSearch(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_PERIODIC
            if (preparePeriodic(profile, stage))
                audited = [=](auto& host) { exercisePeriodic(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_LIFECYCLE
            if (stage == "--grant-compaction" || stage == "--measure-attachment" || stage == "--check-compaction")
                audited = [=](auto& host) { exerciseMeasuredAttachments(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_RETRY
            if (stage == "--retry-failure" || stage == "--retry-once" || stage == "--check-retry")
                audited = [=](auto& host) { exerciseRetry(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_LOCAL_CATALOG
            if (stage == "--catalog" || stage == "--reopen-catalog")
                audited = [=](auto& host) { exerciseLocalCatalog(host, packages, profile, args[4], port, stage == "--reopen-catalog"); };
#endif
#ifdef LOOM_AI_TEST_FILE_PANEL
            if (stage.startsWith("--file-panel"))
                audited = [=](auto& host) { exerciseFilePanel(host, packages, profile, args[4], port, stage); };
#endif
#ifdef LOOM_AI_TEST_PLAN_REVIEW
            if (stage == "--plan-drafts" || stage == "--review-plans" || stage == "--reopen-plans")
                audited = [=](auto& host) { exercisePlanReview(host, packages, profile, args[4], port, stage); };
#endif
        }
        verify(trial.isValid() && (args.size() == 3 || args.size() == 4 || reopening || audited || upgrade),
               "expected runtime packages [local-model]");
        const auto workspace = reopening || audited || upgradeReopen ? args.last() : trial.path();
        QCoreApplication::setApplicationName("LoomStart-" + QDir(workspace).dirName());
#ifdef LOOM_AI_TEST_RETIREMENT
        if (stage.startsWith("--retire-")) verifyRetirementTrial(workspace);
#endif
#if defined(LOOM_AI_TEST_AUTO_PREFIX) || defined(LOOM_AI_TEST_AGENT_CONTEXT)
        if (stage.startsWith("--auto-prefix-") || stage == "--agent-context") {
            const QFileInfo profile(workspace);
            verify(profile.isDir() && !profile.isSymLink() && profile.fileName().startsWith("loom-ctx-") &&
                   profile.canonicalPath() == QDir(QDir::tempPath()).canonicalPath() &&
                   QFileInfo::exists(QDir(workspace).filePath(".context-fixture")),
                   "expected a temporary context test profile");
        }
#endif
#ifdef LOOM_AI_TEST_WORKFLOW_RECOVERY
        if (stage.startsWith("--workflow-recovery-"))
            verifyWorkflowTrial(workspace);
#endif
        const int font = QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/msyh.ttc"));
        if (font >= 0) app.setFont(QFont(QFontDatabase::applicationFontFamilies(font).value(0)));
        QLibrary uiRuntime(QDir(args[1]).absoluteFilePath("plugin_runtime_ui.dll"));
        uiRuntime.setLoadHints(QLibrary::PreventUnloadHint);
        if (!uiRuntime.load()) throw std::runtime_error(uiRuntime.errorString().toStdString());
        auto output = InstalledHost::OutputSupport::Live;
#ifdef LOOM_AI_TEST_DIAGNOSTICS
        if (stage.startsWith("--diagnostics-")) output = diagnosticOutput(workspace, stage);
#endif
        InstalledHost host(args[1], workspace, output);
        if (stage == "--invalid-packages") {
            exerciseInvalidPackages(host, QDir(args[2]));
            host.close();
            return 0;
        }
#ifdef LOOM_AI_TEST_ONLINE
        if (stage == "--online") {
            host.exerciseOnline(QDir(args[2]));
            host.close();
            return 0;
        }
#endif
        if (stage == "--file-bindings") {
            host.exerciseFileBindings(QDir(args[2]));
            host.close();
            return 0;
        }
        if (stage == "--materials") {
            exerciseMaterialGeneration(host, QDir(args[2]));
            host.close();
            return 0;
        }
#ifdef LOOM_AI_TEST_PACKAGE_UPGRADE
        if (upgrade) {
            const QDir previous(args[4]), current(args[2]), profile(workspace);
            if (bundle) exerciseBundleUpgrade(host, previous, current, profile, upgradeReopen);
            if (stage == "--upgrade") exercisePackageUpgrade(host, previous, current, profile);
            if (stage == "--upgrade-reopen") verifyPackageReopened(host, previous, current, profile);
            if (stage == "--companions-reopen") verifyCompanionsReopened(host, previous, current, profile);
            host.close();
            if (!upgradeReopen) {
                const auto stages = bundle ? QStringList{"--bundle-reopen"}
                                           : QStringList{"--upgrade-reopen", "--companions-reopen"};
                for (const auto& next : stages) {
                    QProcess process;
                    process.setProcessChannelMode(QProcess::ForwardedChannels);
                    process.start(app.applicationFilePath(), {args[1], args[2], next, args[4], workspace});
                    verify(process.waitForFinished(45000) && process.exitStatus() == QProcess::NormalExit &&
                           process.exitCode() == 0, "updated packages did not activate on restart");
                }
            }
            return 0;
        }
#endif
        if (audited) {
            audited(host);
            host.close();
            return 0;
        }
        if (!reopening) {
            auto absent = [&] { return !host.chat() && !visible<QToolButton>("PluginRuntimeStartPageDrawer"); };
            verify(absent(), "drawer present without plugins");
            installChat(host, QDir(args[2]), minimal);
            if (args.size() == 4) liveQuestion(host, args[3], QDir(args[2]), QDir(workspace), minimal);
            for (auto id : {"org.loom.ai.ui", "org.loom.ai.session", "org.loom.ai.llm"}) {
                host.setEnabled(id, false);
                until(absent, "unavailable provider left a clickable drawer");
                host.setEnabled(id, true);
                host.showChat();
            }
        }
        if (args.size() == 4 || reopening) {
            host.showChat();
            click("LoomAiSessionsToggle");
            QListWidget* list = nullptr;
            until([&] {
                list = visible<QListWidget>("LoomAiSessions");
                return list && list->count() > 0;
            }, "lost saved conversation on reactivation");
            for (int i = 0; i < list->count(); ++i)
                if (!list->item(i)->data(Qt::UserRole).toString().isEmpty()) {
                    list->itemActivated(list->item(i));
                    break;
                }
            until([&] {
                auto replies = host.chat()->findChildren<QTextBrowser*>("LoomAiReply");
                const QDir installed(args[2]);
                int expected = 2;
                if (!minimal && installed.exists("loom_ai_agent.pluginpkg"))
                    expected = installed.exists("loom_ai_tool_files.pluginpkg") ? 3 : 4;
                return replies.size() == expected
                       && !replies.front()->toPlainText().isEmpty()
                       && !replies.back()->toPlainText().isEmpty();
            }, "saved conversation did not replay all replies");
            verify(!visible<QAbstractButton>("LoomAiStop"), "replay restarted generation");
            if (reopening) host.capture(QDir::current().filePath("start-reopen.png"));
#ifdef LOOM_AI_TEST_GOALS
            if (stage == "--reopen") verifyGoalsReopened(host, QDir(workspace));
#endif
        }
        host.close();
        if (args.size() == 4) {
            QProcess reopened;
            reopened.setProcessChannelMode(QProcess::ForwardedChannels);
            QStringList reopenArgs{args[1], args[2], "--reopen", workspace};
            if (minimal) reopenArgs.append("--minimal");
            reopened.start(app.applicationFilePath(), reopenArgs);
            verify(reopened.waitForFinished(30000) && reopened.exitStatus() == QProcess::NormalExit &&
                   reopened.exitCode() == 0, "new process could not reload saved conversation");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Start integration: " << error.what() << '\n';
        return 1;
    }
}
