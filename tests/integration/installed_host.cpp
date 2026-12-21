/** @file installed_host.cpp
 * @brief 在隔离应用目录中按 2.2 宿主契约启动配置会话、来源查询和桌面。
 */
#include "installed_host.hpp"
#include <plugin_runtime/extensions/qt_module.hpp>
#include <package_compatibility.hpp>
#include <QStandardPaths>
#include <desktop_text.hpp>

#include <loom_ai/ports.hpp>
#include <loom_ai/workspace_browser.hpp>
#include <plugin_runtime/loader/qt_store.hpp>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLineEdit>
#include <QThread>
#include <QToolButton>
#include <algorithm>
#include <iostream>

namespace pr = plugin_runtime;
namespace wb = plugin_runtime::workbench;
using pr::ui::ExtensionAction;

void verify(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void until(std::function<bool()> condition, const char* message, int timeoutMs)
{
    QElapsedTimer limit;
    limit.start();
    while (!condition()) {
        if (limit.elapsed() >= timeoutMs) throw std::runtime_error(message);
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(2);
    }
}

namespace {
QAbstractButton* composerButton(const char* id)
{
    QAbstractButton* button = nullptr;
    until([&] {
        for (auto* top : QApplication::topLevelWidgets()) {
            for (auto* item : top->findChildren<QAbstractButton*>(QString::fromLatin1(id))) {
                if (item->isVisible() && item->isEnabled()) {
                    button = item;
                    return true;
                }
            }
        }
        return false;
    }, id);
    return button;
}
} // namespace

InstalledAgentMode installedAgentMode()
{
    for (auto* top : QApplication::topLevelWidgets()) {
        auto* policy = top->findChild<QAbstractButton*>("LoomAiPolicy");
        if (!policy || !policy->isVisible()) continue;
        // 仅检查按钮本身的隐藏标记，折叠父菜单不能证明 Agent 已经撤下。
        auto* mode = top->findChild<QAbstractButton*>("LoomAiMode");
        verify(mode, "agent mode control missing from policy panel");
        return {!mode->isHidden(), mode->isEnabled(), mode->isChecked()};
    }
    throw std::runtime_error("policy control not visible");
}

void switchInstalledAgentMode(bool agent)
{
    composerButton("LoomAiPolicy")->click();
    auto* mode = composerButton("LoomAiMode");
    verify(mode->isChecked() != agent, "unexpected initial agent mode");
    mode->click();
    until([=] { return installedAgentMode().checked == agent; }, "agent mode did not change");
}

bool InstalledHost::filesDetached() const
{
    using namespace loom_ai::ports;
    auto* page = chat();
    if (!page || published<WorkspaceBrowserPort>(workspaceBrowserKey)) return false;
    auto* toggle = page->findChild<QAbstractButton*>("LoomAiFiles");
    return toggle && toggle->isVisible() && !toggle->isEnabled() && !toggle->isChecked() &&
           !page->findChild<QWidget*>("loomAiFilePanel");
}

void openInstalledModelSettings()
{
    composerButton("LoomAiModel")->click();
    composerButton("LoomAiModelManage")->click();
    until([] {
        for (auto* top : QApplication::topLevelWidgets()) {
            auto* model = top->findChild<QLineEdit*>("LoomAiModelId");
            if (model && model->isVisible() && model->isEnabled()) return true;
        }
        return false;
    }, "model settings did not open");
}

/** @brief 先恢复安装目录并打开唯一的工作区，再让管理器与桌面绑定会话。 */
InstalledHost::InstalledHost(const QString& runtime, const QString& workspace, OutputSupport output)
    : scheduler_(std::make_shared<pr::qt::QtScheduler>()), kernel_(std::make_shared<pr::Kernel>(scheduler_)),
      bootstrap_(std::make_shared<wb::DesktopBootstrap>())
{
    const QDir work(workspace);
    const QDir product(runtime);
    verify(work.mkpath(QStringLiteral(".")), "failed to create isolated workbench directory");
    bootstrap_->workspaceLabel = QStringLiteral("Loom AI Integration");
    const auto english = pr::detail::readMessageFile(product.absoluteFilePath("system/desktop/messages.en.json"));
    const QJsonObject defaults{{wb::desktopModuleId, english}};
    QCoreApplication::instance()->setProperty(pr::detail::bundleMessagesProperty, defaults);
    const auto translated = pr::detail::readMessageFile(product.absoluteFilePath("l10n.desktop.json"));
    bootstrap_->translations.insert(wb::desktopModuleId, translated);
    bootstrap_->preferencesFile = work.absoluteFilePath(QStringLiteral("desktop.json")).toStdString();
    verify(QStandardPaths::isTestModeEnabled(), "installed tests require isolated data paths");
    const auto path = work.absoluteFilePath(QStringLiteral("session.yaml"));
    auto catalog = std::make_shared<pr::extensions::Catalog>();
    auto protection = std::make_unique<wb::WorkspacePurgeRegistry>(
        QDir(pr::extensions::Catalog::defaultRoot()).filePath("uninstall"));
    checked(protection->enter());
    checked(catalog->recover(path));
    checked(catalog->collectRetired());
    wb::WorkspacePolicy policy;
    policy.contract = QStringLiteral(LOOM_TEST_CONTRACT);
    auto inputs = std::make_shared<wb::WorkspaceInputs>();
    inputs->catalog = catalog;
    inputs->scheduler = scheduler_;
    inputs->closing = [this] { return closing_; };
    inputs->selected = [] { return QString{}; };
    inputs->requested = [] { return pr::Result<QString>::success({}); };
    inputs->platformVersion = QStringLiteral(LOOM_TEST_VERSION);
    inputs->workbenchContract = policy.contract;
#ifdef LOOM_AI_TEST_PURGE
    verify(inputs->githubOAuthClientId.isEmpty() && !inputs->platformReleaseSource,
           "purge host cannot accept an account or platform update source");
    mountPurgeFixtures(workspace, policy);
#endif
    workspace_ = std::make_shared<wb::HostWorkspace>(scheduler_, kernel_, catalog, std::move(protection),
        [this](const auto& package, auto source) { return loadWorkspacePackage(package, source); },
        wb::HostWorkspace::Log{}, QVector<pr::extensions::Package>{}, pr::extensions::Language{}, std::move(policy));
    auto disk = checked(pr::loader::readConfigurationFile(path));
    const std::string initial = disk.version.exists ? disk.text : pr::loader::emptyWorkspaceYaml;
    checked(workspace_->open(checked(pr::loader::parseConfiguration(initial)), std::nullopt,
        std::make_shared<pr::loader::QtConfigurationWriter>(path), std::move(disk)));
    session_ = workspace_->session();
    auto hostInputs = checked(kernel_->registerPlugin("test.installed.workbench.inputs",
        [this, inputs](pr::Context context) {
            const auto translator = std::make_shared<pr::detail::DesktopMessageTranslator>(bootstrap_->translations);
            QCoreApplication::installTranslator(translator.get());
            auto effect = context.effect([translator](pr::EffectSetupContext setup) {
                auto cleanup = setup.addCleanup([translator] {
                    QCoreApplication::removeTranslator(translator.get());
                    return pr::completedTask();
                });
                return cleanup.hasValue() ? pr::completedTask() : pr::failedTask(cleanup.error());
            }, "integration.translations");
            if (!effect.hasValue()) return pr::failedTask(effect.error());
            checked(context.provide({pr::module::workspaceOriginService},
                std::make_shared<pr::module::OriginLookup>(workspace_->originLookup())));
            checked(context.provide({wb::workspaceInputsKey}, inputs));
            checked(context.provide({wb::desktopBootstrapKey}, bootstrap_));
            checked(context.provide({wb::schedulerService},
                std::make_shared<std::shared_ptr<pr::qt::QtScheduler>>(scheduler_)));
            return pr::completedTask();
        }, {},
        {pr::ServiceOutput::of<pr::module::OriginLookup>({pr::module::workspaceOriginService}),
         pr::ServiceOutput::of<wb::WorkspaceInputs>({wb::workspaceInputsKey}),
         pr::ServiceOutput::of<wb::DesktopBootstrap>({wb::desktopBootstrapKey}),
         pr::ServiceOutput::of<std::shared_ptr<pr::qt::QtScheduler>>({wb::schedulerService})}));
    settled(checked(kernel_->mount(hostInputs)).ready());
    pr::RuntimeId logRuntime;
    if (output == OutputSupport::Archived) {
        auto logInputs = checked(kernel_->registerPlugin("test.installed.run-log.inputs", [workspace](pr::Context context) {
            checked(context.provide({wb::desktopLogBootstrapKey},
                std::make_shared<wb::DesktopLogBootstrap>(wb::DesktopLogBootstrap{workspace, QStringLiteral(LOOM_TEST_VERSION)})));
            return pr::completedTask();
        }, {}, {pr::ServiceOutput::of<wb::DesktopLogBootstrap>({wb::desktopLogBootstrapKey})}));
        settled(checked(kernel_->mount(logInputs)).ready());
        logRuntime = mount(product.absoluteFilePath(QStringLiteral("system/runtime-logs/module.json")), wb::desktopLogsContract());
        const auto logger = checked(kernel_->services().find<wb::DesktopRunLogOwnerHandle>({wb::desktopLogOwnerKey}));
        checked(logger.withService([&](const auto& owner) { logOwner_ = owner; }));
        verify(bool(logOwner_), "installed Run Logs did not publish its active archive owner");
    }
    const auto extensionsRuntime = mount(product.absoluteFilePath(QStringLiteral("system/workspace-extensions/module.json")),
        wb::workspaceExtensionsContract());
    bootstrap_->extensionSession = [this] {
        return kernel_->services().find<wb::WorkspaceExtensionSession>({wb::workspaceSessionKey});
    };
    checked(checked(bootstrap_->extensionSession()).withService([&](wb::WorkspaceExtensionSession& service) {
        service.bindWorkspace(workspace_);
        controls_ = service.controls();
        verify(bool(controls_), "installed extension manager did not publish controls");
        bootstrap_->extensions = controls_;
    }));
    if (output == OutputSupport::Archived) bootstrap_->archive = outputArchive();
    pr::RealmMap desktopRealms;
    if (output == OutputSupport::Unavailable) {
        // Keep the real desktop and its other public services while hiding the optional output port from workspace plugins.
        desktopRealms = checked(desktopRealms.isolate(wb::outputService, checked(kernel_->services().createRealm())));
    }
    const auto desktopRuntime = mount(product.absoluteFilePath(QStringLiteral("system/desktop/module.json")),
                                      wb::desktopContract(), desktopRealms);

    auto& protectedRuntimes = desktopProtected_;
    for (const auto& entry : workspace_->residents()) protectedRuntimes.push_back(entry.second.outputSource.runtime);
    protectedRuntimes.push_back(extensionsRuntime);
    protectedRuntimes.push_back(desktopRuntime);
    if (logRuntime.valid()) protectedRuntimes.push_back(logRuntime);
    const auto desktop = bootstrap_->window.lock();
    verify(bool(desktop), "installed desktop did not construct its window");
    checked(desktop->bindWorkspace(kernel_, session_, initial, protectedRuntimes));
    const auto accepted = checked(session_->apply(checked(session_->preview(initial))));
    const auto result = settled(accepted.settled);
    verify(result.outcome == pr::loader::PlanOutcome::Applied
        || result.outcome == pr::loader::PlanOutcome::Pending, "installed workspace did not apply");
    checked(desktop->show());
}

InstalledHost::~InstalledHost()
{
    try { close(); }
    catch (const std::exception& error) { std::cerr << "Host cleanup: " << error.what() << '\n'; }
}

pr::RuntimeId InstalledHost::mount(const QString& manifest, pr::module::QtPlugin contract, const pr::RealmMap& realms)
{
    const auto file = QFileInfo(manifest);
    const auto name = contract.id;
    const auto loaded = pr::module::loadQtModule(file.absolutePath().toStdString(), manifest.toStdString());
    if (!loaded.hasValue()) throw std::runtime_error(name + ": " + loaded.error().message);
    const auto runtime = checked(pr::module::qtRuntime(loaded.value().generation, std::move(contract), scheduler_));
    const auto registered = checked(kernel_->registerRuntime(name, runtime));
    const auto instance = checked(kernel_->mount(registered, {}, realms));
    settled(instance.ready());
    if (name == wb::desktopId) {
        desktopRuntime_ = registered;
        desktopInstance_ = instance;
        desktopRealms_ = realms;
    }
    return registered.id();
}

/** @brief 注册经安装目录复核的模块并交付其真实服务声明与来源代次。 */
pr::Result<wb::LoadedWorkspaceRuntime> InstalledHost::loadWorkspacePackage(
    const pr::extensions::Package& package, pr::extensions::ExtensionSource source)
{
    using Reply = pr::Result<wb::LoadedWorkspaceRuntime>;
    try {
        verify(wb::supportsWorkbenchContract(package, QStringLiteral(LOOM_TEST_CONTRACT)), "wrong contract");
        const auto loaded = checked(pr::extensions::loadQtExtension(package.manifestPath, package.moduleId,
            package.pluginId, package.sha256, source));
        const auto name = package.pluginId.toStdString();
        auto runtime = checked(pr::module::qtRuntime(loaded.generation, pr::module::QtPlugin::declared(name), scheduler_));
        const auto registered = checked(kernel_->registerRuntime(name, runtime));
        const auto origin = checked(pr::module::ModuleManager().runtimeOrigin(registered.id()));
        verify(origin.has_value() && origin->moduleId == package.moduleId.toStdString()
            && origin->pluginId == name && origin->generation == loaded.generation,
            "installed module did not match the reviewed package identity");
        std::cout << "pid=" << QCoreApplication::applicationPid() << " " << name << " "
                  << package.version.toStdString() << " runtime=" << registered.id().value()
                  << " generation=" << loaded.generation.value() << " dll=" << package.sha256.toStdString()
                  << " archive=" << package.packageHash.toStdString() << '\n';
        return Reply::success({std::move(runtime), {registered.id(), loaded.generation, origin->moduleId,
                                            package.version.toStdString(), origin->pluginId}});
    } catch (const std::exception& error) {
        return Reply::failure(pr::makeError(pr::ErrorCode::ModuleLoad, error.what()));
    }
}

pr::Task<pr::ui::ExtensionPreview> InstalledHost::previewPackage(const QString& package) const
{
    waitForBindings();
    return controls_->preview(package);
}

pr::Task<void> InstalledHost::installReviewed(const pr::ui::ExtensionPreview& review)
{
    waitForBindings();
    return controls_->installReviewed(review);
}

QString InstalledHost::install(const QString& package, const QString& expectedModuleId)
{
    std::cout << "Review " << expectedModuleId.toStdString() << std::endl;
    const auto review = settled(previewPackage(package));
    verify(review.item.id == expectedModuleId && !review.sha256.isEmpty(),
        "the package review did not identify the expected module");
    settled(installReviewed(review));
    verify(installed(expectedModuleId).packageHash == review.sha256, "reviewed archive digest was not installed");
    return review.sha256;
}

pr::ui::ExtensionItem InstalledHost::installed(const QString& moduleId) const
{
    const auto inventory = checked(controls_->list());
    const auto item = std::find_if(inventory.cbegin(), inventory.cend(),
        [&](const auto& entry) { return entry.id == moduleId && !entry.missing && !entry.builtin; });
    verify(item != inventory.cend(), "extension inventory is missing an installed package");
    return *item;
}

bool InstalledHost::hasExtension(const QString& moduleId) const
{
    const auto inventory = checked(controls_->list());
    return std::any_of(inventory.cbegin(), inventory.cend(),
        [&](const auto& entry) { return entry.id == moduleId || entry.moduleId == moduleId; });
}

QString InstalledHost::activeModuleVersion(const QString& moduleId) const
{
    // The catalog can already select a newer package while the previous DLL remains active.
    const auto sources = checked(controls_->outputSources());
    const auto running = checked(kernel_->snapshot());
    for (const auto& source : sources) {
        if (source.moduleId != moduleId.toStdString()) continue;
        for (const auto& instance : running.instances) {
            if (instance.runtime != source.runtime || instance.state != pr::InstanceState::Active) continue;
            const auto origin = checked(pr::module::ModuleManager().runtimeOrigin(instance.runtime));
            verify(origin && origin->generation == source.generation && origin->moduleId == source.moduleId &&
                   origin->pluginId == source.pluginId, "active module does not match the loaded generation");
            return QString::fromStdString(source.moduleVersion);
        }
    }
    return {};
}

void InstalledHost::waitForBindings() const
{
    // 处理刚提交的工作区变更，子实例的装载可能还留在 Qt 队列中。
    QApplication::processEvents(QEventLoop::AllEvents);
    until([this] {
        const auto snapshot = checked(kernel_->snapshot(pr::KernelView::Tree));
        return std::none_of(snapshot.instances.begin(), snapshot.instances.end(), [](const auto& instance) {
            return instance.state == pr::InstanceState::Loading || instance.state == pr::InstanceState::Unloading;
        });
    }, "child services did not finish transitioning");
}

pr::Task<void> InstalledHost::changeEnabled(const QString& moduleId, bool enabled)
{
    waitForBindings();
    const auto current = installed(moduleId);
    return controls_->apply(enabled ? ExtensionAction::Enable : ExtensionAction::Disable,
        moduleId, {}, current.packageHash);
}

void InstalledHost::setEnabled(const QString& moduleId, bool enabled)
{
    settled(changeEnabled(moduleId, enabled));
}

void InstalledHost::disableEntry(const std::string& pluginId)
{
    const auto revision = checked(session_->snapshot()).coordinator.desiredRevision;
    const auto accepted = checked(session_->setEnabled(pluginId, false, revision));
    const auto result = settled(accepted.settled);
    verify(result.outcome == pr::loader::PlanOutcome::Applied, "workspace retirement was not applied");
    const auto saved = settled(checked(session_->save(accepted.revision)));
    verify(saved.outcome == pr::loader::SaveOutcome::Written, "workspace retirement was not persisted");
}

void InstalledHost::remove(const QString& moduleId, bool removeWorkspaceConfiguration)
{
    waitForBindings();
    const auto current = installed(moduleId);
    const auto action = removeWorkspaceConfiguration ? ExtensionAction::UninstallAndRemoveWorkspaceConfig : ExtensionAction::Uninstall;
    settled(controls_->apply(action, moduleId, {}, current.packageHash));
}

void InstalledHost::configureHistory(const QString& directory)
{
    configureEntry("loom.ai.session", QJsonObject{{"historyDir", directory}});
}

void InstalledHost::configureEntry(const std::string& pluginId, const QJsonObject& settings)
{
    waitForBindings();
    const auto current = checked(session_->snapshot()).coordinator.desired;
    verify(bool(current), "installation did not leave a workspace configuration");
    const auto draft = checked(pr::loader::setEntryConfiguration(current->source(), pluginId,
        QJsonDocument(settings).toJson(QJsonDocument::Compact).toStdString()));
    const auto edit = checked(session_->apply(checked(session_->preview(draft.normalizedYaml()))));
    const auto applied = settled(edit.settled);
    verify(applied.outcome == pr::loader::PlanOutcome::Applied, "test plugin configuration update failed");
    const auto saved = settled(checked(session_->save(edit.revision)));
    verify(saved.outcome == pr::loader::SaveOutcome::Written || saved.outcome == pr::loader::SaveOutcome::Unchanged,
        "test plugin configuration update was not persisted");
}

void InstalledHost::publishIncompatibleAgent()
{
    using namespace loom_ai::ports;
    class WrongMajor final : public AgentPort {
    public:
        Task start(RunInput, Delta, Update, std::shared_ptr<AgentReply>) override
        {
            throw std::runtime_error("LLM invoked a provider registered under the wrong major version");
        }
        bool answer(const QString&, const QString&, bool) override { return false; }
    };
    const pr::ServiceKey key{agentKey, 2};
    const auto fixture = checked(kernel_->registerPlugin("test.incompatible.agent",
        [key](pr::Context context) {
            checked(context.provide<AgentPort>(key, std::make_shared<WrongMajor>()));
            return pr::completedTask();
        }, {}, {pr::ServiceOutput::of<AgentPort>(key)}));
    settled(checked(kernel_->mount(fixture)).ready());
    verify(kernel_->services().find<AgentPort>(key).hasValue(), "the incompatible fixture did not publish");
}

QWidget* InstalledHost::chat() const
{
    for (auto* top : QApplication::topLevelWidgets()) {
        if (auto* page = top->findChild<QWidget*>(QStringLiteral("LoomAiStartConversation")); page && page->isVisible())
            return page;
    }
    return nullptr;
}

void InstalledHost::detachDesktop()
{
    verify(desktopInstance_ && !bootstrap_->window.expired(), "no live desktop instance");
    checked(bootstrap_->window.lock()->checkDetach());
    const auto result = settled(desktopInstance_->stop());
    verify(result.quiescent && result.errors.empty(), "desktop release failed");
    desktopInstance_.reset();
    until([&] { return bootstrap_->window.expired() && !chat(); }, "old desktop was retained");
    waitForBindings();
}

void InstalledHost::reattachDesktop()
{
    verify(!desktopInstance_ && desktopRuntime_, "desktop still attached");
    desktopInstance_ = checked(kernel_->mount(*desktopRuntime_, {}, desktopRealms_));
    settled(desktopInstance_->ready());
    const auto desktop = bootstrap_->window.lock();
    const auto state = checked(session_->snapshot()).coordinator.desired;
    verify(desktop && state, "desktop or workspace unavailable on reattach");
    checked(desktop->bindWorkspace(kernel_, session_, state->source().normalizedYaml(), desktopProtected_));
    checked(desktop->show());
}

void InstalledHost::showChat()
{
    if (chat()) return;
    QToolButton* drawer = nullptr;
    until([&] {
        for (auto* top : QApplication::topLevelWidgets()) {
            auto* button = top->findChild<QToolButton*>(QStringLiteral("PluginRuntimeStartPageDrawer"));
            if (button && button->isVisible() && button->isEnabled()) {
                drawer = button;
                return true;
            }
        }
        return false;
    }, "start page did not receive the conversation");
    drawer->click();
    until([&] { return chat() != nullptr; }, "drawer did not open the embedded conversation");
}

void InstalledHost::capture(const QString& path) const
{
    auto* page = chat();
    verify(page != nullptr && page->window()->grab().save(path), "failed to capture the installed Loom desktop");
}

QStringList InstalledHost::notificationTexts() const
{
    QStringList texts;
    const auto service = checked(kernel_->services().find<pr::ui::NotificationService>({wb::notificationsService}));
    checked(service.withService([&](pr::ui::NotificationService& notifications) {
        for (const auto& item : checked(notifications.snapshot()))
            texts.append(QString::fromStdString(item.notification.text));
    }));
    return texts;
}

std::vector<pr::ui::OutputEntry> InstalledHost::outputEntries() const
{
    const auto endpoint = checked(kernel_->services().find<pr::ui::OutputService>({wb::outputService}));
    std::vector<pr::ui::OutputEntry> records;
    checked(endpoint.withService([&](const auto& output) { records = checked(output.snapshot()); }));
    return records;
}

QString InstalledHost::outputOwnerModule(const pr::ContextIdentity& owner) const
{
    const auto running = checked(kernel_->snapshot());
    for (const auto& instance : running.instances) {
        if (instance.instance == owner.instance && instance.epoch == owner.epoch) {
            const auto origin = checked(pr::module::ModuleManager().runtimeOrigin(instance.runtime));
            return origin ? QString::fromStdString(origin->moduleId) : QString{};
        }
    }
    return {};
}

pr::ui::detail::DesktopArchiveHandle InstalledHost::outputArchive() const
{
    const auto endpoint = checked(kernel_->services().find<pr::ui::detail::DesktopArchiveHandle>({wb::desktopLogServiceKey}));
    pr::ui::detail::DesktopArchiveHandle archive;
    checked(endpoint.withService([&](const auto& active) { archive = active; }));
    verify(bool(archive), "installed Run Logs did not publish an archive");
    return archive;
}

void InstalledHost::close()
{
    if (closed_) return;
    const auto running = checked(kernel_->snapshot());
    for (const auto& instance : running.instances) {
        if (instance.state != pr::InstanceState::Active) continue;
        std::cout << "pid=" << QCoreApplication::applicationPid() << " runtime=" << instance.runtime.value()
                  << " instance=" << instance.instance.value() << " epoch=" << instance.epoch << '\n';
    }
    closing_ = true;
    bootstrap_->extensions.reset();
    controls_.reset();
    if (session_) settled(session_->close());
    const auto closed = settled(kernel_->close());
    verify(closed.quiescent && closed.errors.empty(), "installed host retained resources after shutdown");
    if (logOwner_) {
        logOwner_->finish(true);
        logOwner_.reset();
    }
    checked(scheduler_->close());
    closed_ = true;
}
