#include "../installed_host.hpp"
#ifdef LOOM_AI_TEST_LOCAL_CATALOG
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

void liveQuestion(InstalledHost& host, QString model, const QDir& packages, [[maybe_unused]] const QDir& workspace)
{
    click("LoomAiModel");
    until([] { return visible<QLineEdit>("LoomAiModelId"); }, "model settings did not open");
    visible<QLineEdit>("LoomAiEndpoint")->setText(loopbackEndpoint());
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
    host.capture(QDir::current().filePath("start-live.png"));
#if defined(LOOM_AI_TEST_HISTORY) || defined(LOOM_AI_TEST_IMAGES)
    exerciseAttachments(host);
#endif
#ifdef LOOM_AI_TEST_LIFECYCLE
    exerciseLifecycle(host);
#endif
#ifdef LOOM_AI_TEST_REQUIRE_AGENT
    verify(packages.exists("loom_ai_agent.pluginpkg"), "enhanced testing requires the Agent package");
#endif
    if (!packages.exists("loom_ai_agent.pluginpkg")) return;
    verify(!visible<QAbstractButton>("LoomAiMode"), "Agent available without a provider");
    host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
    host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
    host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
    host.installed("org.loom.ai.harness");
    host.showChat();
    click("LoomAiMode");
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
    click("LoomAiMode");
    host.setEnabled("org.loom.ai.harness", false);
    until([] { return !visible<QAbstractButton>("LoomAiMode"); }, "invalid agent mode after losing Harness");
    verify(host.chat() != nullptr, "lost basic chat after disabling Harness");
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
        const auto args = app.arguments();
        const bool reopening = args.size() == 5 && args[3] == "--reopen";
        bool panel = false, plans = false, catalog = false;
#ifdef LOOM_AI_TEST_LOCAL_CATALOG
        catalog = args.size() == 7 && (args[3] == "--catalog" || args[3] == "--reopen-catalog");
#endif
#ifdef LOOM_AI_TEST_FILE_PANEL
        panel = args.size() == 7 && (args[3] == "--file-panel" || args[3] == "--reopen-file-panel");
#endif
#ifdef LOOM_AI_TEST_PLAN_REVIEW
        plans = args.size() == 7 && (args[3] == "--plan-drafts" || args[3] == "--review-plans" || args[3] == "--reopen-plans");
#endif
        verify(trial.isValid() && (args.size() == 3 || args.size() == 4 || reopening || panel || plans || catalog),
               "expected runtime packages [local-model]");
        const auto workspace = reopening || panel || plans || catalog ? args.last() : trial.path();
        QCoreApplication::setApplicationName("LoomStart-" + QDir(workspace).dirName());
        const int font = QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/msyh.ttc"));
        if (font >= 0) app.setFont(QFont(QFontDatabase::applicationFontFamilies(font).value(0)));
        QLibrary uiRuntime(QDir(args[1]).absoluteFilePath("plugin_runtime_ui.dll"));
        uiRuntime.setLoadHints(QLibrary::PreventUnloadHint);
        if (!uiRuntime.load()) throw std::runtime_error(uiRuntime.errorString().toStdString());
        InstalledHost host(args[1], workspace);
#ifdef LOOM_AI_TEST_LOCAL_CATALOG
        if (catalog) {
            exerciseLocalCatalog(host, QDir(args[2]), QDir(workspace), args[4], args[5].toUShort(), args[3] == "--reopen-catalog");
            host.close();
            return 0;
        }
#endif
#ifdef LOOM_AI_TEST_PLAN_REVIEW
        if (plans) {
            exercisePlanReview(host, QDir(args[2]), QDir(workspace), args[4], args[5].toUShort(), args[3]);
            host.close();
            return 0;
        }
#endif
#ifdef LOOM_AI_TEST_FILE_PANEL
        if (panel) {
            exerciseFilePanel(host, QDir(args[2]), QDir(workspace), args[4], args[5].toUShort(), args[3] == "--reopen-file-panel");
            host.close();
            return 0;
        }
#endif
        if (!reopening) {
            auto absent = [&] { return !host.chat() && !visible<QToolButton>("PluginRuntimeStartPageDrawer"); };
            verify(absent(), "drawer present without plugins");
            host.install(QDir(args[2]).filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
            for (auto id : {"org.loom.ai.ui", "org.loom.ai.session", "org.loom.ai.compaction"}) host.installed(id);
            host.showChat();
            host.setEnabled("org.loom.ai.compaction", false);
            host.showChat();
            if (args.size() == 4) liveQuestion(host, args[3], QDir(args[2]), QDir(workspace));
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
                return replies.size() == (QDir(args[2]).exists("loom_ai_agent.pluginpkg") ? 3 : 2)
                       && !replies.front()->toPlainText().isEmpty()
                       && !replies.back()->toPlainText().isEmpty();
            }, "saved conversation did not replay all replies");
            verify(!visible<QAbstractButton>("LoomAiStop"), "replay restarted generation");
            if (reopening) host.capture(QDir::current().filePath("start-reopen.png"));
#ifdef LOOM_AI_TEST_GOALS
            if (reopening) verifyGoalsReopened(host, QDir(workspace));
#endif
        }
        host.close();
        if (args.size() == 4) {
            QProcess reopened;
            reopened.setProcessChannelMode(QProcess::ForwardedChannels);
            reopened.start(app.applicationFilePath(), {args[1], args[2], "--reopen", workspace});
            verify(reopened.waitForFinished(30000) && reopened.exitStatus() == QProcess::NormalExit &&
                   reopened.exitCode() == 0, "new process could not reload saved conversation");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Start integration: " << error.what() << '\n';
        return 1;
    }
}
