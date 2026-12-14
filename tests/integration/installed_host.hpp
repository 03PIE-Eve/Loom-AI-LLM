#pragma once

#include <desktop_contract.hpp>
#include <workspace_extension_contract.hpp>
#include <functional>

template<class T>
T checked(plugin_runtime::Result<T> result)
{
    if (!result.hasValue()) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

void verify(bool condition, const char* message);
inline QString loopbackEndpoint()
{
    return QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(LOOM_AI_TEST_PORT);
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
    void setEnabled(const QString& moduleId, bool enabled);
    void remove(const QString& moduleId, bool removeWorkspaceConfiguration = false);
#ifdef LOOM_AI_TEST_PURGE
    void purgeData(const QString& moduleId);
    bool rejectsPurge(const QString& moduleId, const QString& hash);
    QStringList createHarnessCopy(const QString& path, const QByteArray& bytes, const QString& journal);
#endif
    void configureHistory(const QString& directory);
    void configureEntry(const std::string& pluginId, const QJsonObject& settings);
    void publishIncompatibleAgent();
#ifdef LOOM_AI_TEST_AGENT_CONTEXT
    void publishContextProbeAgent();
#endif
    void showChat();
    QWidget* chat() const;
    void capture(const QString& path) const;
    QStringList notificationTexts() const;
    std::vector<plugin_runtime::ui::OutputEntry> outputEntries() const;
    QString outputOwnerModule(const plugin_runtime::ContextIdentity& owner) const;
    plugin_runtime::ui::detail::DesktopArchiveHandle outputArchive() const;
    void close();

    template<class T>
    bool published(const char* key) const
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
    void mountPurgeFixtures(const QString& workspace);
#endif
    plugin_runtime::RuntimeId mount(const QString& manifest, plugin_runtime::module::QtPlugin contract,
                                    const plugin_runtime::RealmMap& realms = {});
    plugin_runtime::Result<plugin_runtime::workbench::LoadedWorkspaceRuntime> loadWorkspacePackage(
        const plugin_runtime::extensions::Package& package);

    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::shared_ptr<plugin_runtime::Kernel> kernel_;
    std::shared_ptr<plugin_runtime::loader::ConfigurationSession> session_;
    std::shared_ptr<plugin_runtime::workbench::DesktopBootstrap> bootstrap_;
    std::shared_ptr<plugin_runtime::ui::ExtensionControls> controls_;
    plugin_runtime::workbench::DesktopRunLogOwnerHandle logOwner_;
    bool closing_ = false;
    bool closed_ = false;
};
