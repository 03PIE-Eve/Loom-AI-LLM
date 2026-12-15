#include "gateway.hpp"
#include <plugin_runtime/module/qt_plugin.hpp>
#include <QStandardPaths>

namespace pr = plugin_runtime;
using namespace loom_ai::ports;

class LlmInstance final : public QObject, public pr::module::IQtInstanceV1 {
    Q_OBJECT
    Q_INTERFACES(plugin_runtime::module::IQtInstanceV1)
public:
    pr::Task<void> activate(pr::Context root) override
    {
        pr::Runtime publisher([](pr::Context ctx) {
            const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
            auto gateway = std::make_shared<loom_ai::Gateway>(directory, pr::CancellationToken{});
            auto effect = ctx.effect([gateway](pr::EffectSetupContext setup) {
                gateway->bind(setup.cancellation());
                auto cleanup = setup.addCleanup([gateway] { return gateway->drain(); });
                return cleanup.hasValue() ? pr::completedTask() : pr::failedTask(cleanup.error());
            }, "loom.ai.gateway.transport");
            if (!effect.hasValue()) return pr::failedTask(effect.error());
            const auto inference = ctx.provide<GatewayPort>({gatewayKey}, gateway);
            if (!inference.hasValue()) return pr::failedTask(inference.error());
            const auto settings = ctx.provide<ModelSettingsPort>({modelSettingsKey}, gateway);
            if (!settings.hasValue()) return pr::failedTask(settings.error());
            const auto catalog = ctx.provide<ModelCatalogPort>({modelCatalogKey}, gateway);
            return catalog.hasValue() ? effect.value().ready() : pr::failedTask(catalog.error());
        }, {}, {pr::ServiceOutput::of<GatewayPort>({gatewayKey}), pr::ServiceOutput::of<ModelSettingsPort>({modelSettingsKey}),
                pr::ServiceOutput::of<ModelCatalogPort>({modelCatalogKey})});
        const auto child = root.inject(publisher);
        return child.hasValue() ? pr::completedTask() : pr::failedTask(child.error());
    }
};

class LlmFactory final : public QObject, public pr::module::IQtPluginV1, public pr::module::IQtPluginDataUninstallV1 {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.pluginruntime.IQtPluginV1/1.0" FILE "plugin_runtime_plugin_metadata.json")
    Q_INTERFACES(plugin_runtime::module::IQtPluginV1 plugin_runtime::module::IQtPluginDataUninstallV1)
public:
    QStringList pluginIds() const override { return {QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID)}; }
    QObject* create(const QString& id) override
    { return id == QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID) ? new LlmInstance : nullptr; }
    pr::Result<void> deleteLocalData(const QString& pluginId, const QStringList&) override
    {
        if (pluginId != QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID))
            return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigInvalid, "Wrong plugin ID for model data removal"));
        return loom_ai::removeGatewayData(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    }
};
#include "plugin.moc"
