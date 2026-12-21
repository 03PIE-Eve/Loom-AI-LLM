/** @file installed_host.hpp
 * @brief 在隔离目录组装真实工作台和原生 AI 测试包。
 */
#pragma once

#include <desktop_contract.hpp>
#include <plugin_runtime/host/workspace.hpp>
#include <functional>
#include <optional>

namespace loom_ai::ports { struct Material; }
class QDir;

template<class T>
T checked(plugin_runtime::Result<T> result)
{
    if (!result.hasValue()) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

void verify(bool condition, const char* message);
/** @brief 经真实的模型与强度菜单进入管理对话框。 */
void openInstalledModelSettings();
/** @brief 审批菜单折叠时仍能核对模式入口是否可用。 */
struct InstalledAgentMode {
    bool offered = false;
    bool enabled = false;
    bool checked = false;
};
InstalledAgentMode installedAgentMode();
void switchInstalledAgentMode(bool agent);
inline QString loopbackEndpoint(quint16 port = LOOM_AI_TEST_PORT)
{
    return QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(port);
}
void until(std::function<bool()> condition, const char* message, int timeoutMs = 10000);

template<class T>
T settled(const plugin_runtime::Task<T>& task)
{
    until([&] { return task.isReady(); }, "the host task did not settle");
    const auto result = task.tryResult();
    if (!result->hasValue()) throw std::runtime_error(result->error().message);
    return result->value();
}

template<>
inline void settled(const plugin_runtime::Task<void>& task)
{
    until([&] { return task.isReady(); }, "the host task did not settle");
    const auto result = task.tryResult();
    if (!result->hasValue()) throw std::runtime_error(result->error().message);
}

/** @brief 持有测试工作区与宿主对象，所有操作在 Qt 所有者线程发起。 */
class InstalledHost final {
public:
    enum class OutputSupport { Live, Archived, Unavailable };

    InstalledHost(const QString& runtime, const QString& workspace, OutputSupport output = OutputSupport::Live);
    ~InstalledHost();

    plugin_runtime::Task<plugin_runtime::ui::ExtensionPreview> previewPackage(const QString& package) const;
    plugin_runtime::Task<void> installReviewed(const plugin_runtime::ui::ExtensionPreview& review);
    QString install(const QString& package, const QString& expectedModuleId);
    plugin_runtime::ui::ExtensionItem installed(const QString& moduleId) const;
    QString activeModuleVersion(const QString& moduleId) const;
    bool hasExtension(const QString& moduleId) const;
    /** @brief 等到子服务完成发布或撤回后才发起下一次管理操作。 */
    void waitForBindings() const;
    /** @brief 发起受管理的启停，安全点前由调用者持有未完成任务。 */
    plugin_runtime::Task<void> changeEnabled(const QString& moduleId, bool enabled);
    void setEnabled(const QString& moduleId, bool enabled);
    /** @brief 通过工作区配置会话撤销提供者，保留管理器等待与配置退役两种真实路径。 */
    void disableEntry(const std::string& pluginId);
    void remove(const QString& moduleId, bool removeWorkspaceConfiguration = false);
#ifdef LOOM_AI_TEST_PURGE
    void purgeData(const QString& moduleId);
    bool rejectsPurge(const QString& moduleId, const QString& hash);
    QStringList createHarnessCopy(const QString& path, const QByteArray& bytes, const QString& journal);
#endif
    void configureHistory(const QString& directory);
    void configureEntry(const std::string& pluginId, const QJsonObject& settings);
    /** @brief 用真实 Harness 检查 Materials 退役后旧批准无效和新授权恰好一次。 */
    void exerciseMaterialApproval(const QDir& packages, const loom_ai::ports::Material& material);
#ifdef LOOM_AI_TEST_ONLINE
    /** @brief 从正式发行页安装，每个下载包及配套均须匹配本地批准过的归档。 */
    void exerciseOnline(const QDir& packages);
#endif
    /** @brief 验证文件服务晚到、错型后的恢复、桌面重挂和强依赖撤回。 */
    void exerciseFileBindings(const QDir& packages);
    void publishIncompatibleAgent();
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
    void publishContextProbeAgent();
#endif
    /** @brief 等待真实桌面完全释放，保持工作区和业务插件存活。 */
    void detachDesktop();
    /** @brief 用原桌面运行时新建实例并绑定最新工作区。 */
    void reattachDesktop();
    void showChat();
    QWidget* chat() const;
    /** @brief 服务撤下时保留不可操作的图标，插件所有的面板必须释放。 */
    bool filesDetached() const;
    void capture(const QString& path) const;
    QStringList notificationTexts() const;
    std::vector<plugin_runtime::ui::OutputEntry> outputEntries() const;
    QString outputOwnerModule(const plugin_runtime::ContextIdentity& owner) const;
    plugin_runtime::ui::detail::DesktopArchiveHandle outputArchive() const;
    void close();

    /** @brief 保留带主版本的服务键，字符常量按首版键查询。 */
    template<class T, class Key>
    bool published(const Key& key) const
    {
        return kernel_->services().find<T>({key}).hasValue();
    }

    template<class T>
    plugin_runtime::ServiceRef<T> service(const plugin_runtime::ServiceKey& key) const
    {
        return checked(kernel_->services().find<T>({key}));
    }

private:
#ifdef LOOM_AI_TEST_PURGE
    void mountPurgeFixtures(const QString& workspace, plugin_runtime::workbench::WorkspacePolicy& policy);
#endif
    plugin_runtime::RuntimeId mount(const QString& manifest, plugin_runtime::module::QtPlugin contract,
                                    const plugin_runtime::RealmMap& realms = {});
    plugin_runtime::Result<plugin_runtime::workbench::LoadedWorkspaceRuntime> loadWorkspacePackage(
        const plugin_runtime::extensions::Package& package, plugin_runtime::extensions::ExtensionSource source);

    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::shared_ptr<plugin_runtime::Kernel> kernel_;
    std::shared_ptr<plugin_runtime::workbench::HostWorkspace> workspace_;
    std::shared_ptr<plugin_runtime::loader::ConfigurationSession> session_;
    std::shared_ptr<plugin_runtime::workbench::DesktopBootstrap> bootstrap_;
    std::shared_ptr<plugin_runtime::ui::ExtensionControls> controls_;
    plugin_runtime::workbench::DesktopRunLogOwnerHandle logOwner_;
    std::optional<plugin_runtime::Runtime> desktopRuntime_;
    std::optional<plugin_runtime::Instance> desktopInstance_;
    plugin_runtime::RealmMap desktopRealms_;
    std::vector<plugin_runtime::RuntimeId> desktopProtected_;
    bool closing_ = false;
    bool closed_ = false;
};
