#pragma once
#include <loom_ai/gateway.hpp>
#include <loom_ai/model_catalog.hpp>
#include <QObject>

namespace loom_ai {
class Gateway final : public QObject, public ports::GatewayPort, public ports::ModelSettingsPort,
                      public ports::ModelCatalogPort {
public:
    Gateway(QString directory, plugin_runtime::CancellationToken retirement);
    void bind(plugin_runtime::CancellationToken lifetime) { lifetime_ = lifetime; }
    ports::ModelRoute current() const override;
    plugin_runtime::Task<void> save(ports::ModelSettingsChange) override;
    plugin_runtime::Task<QStringList> discover(QString, plugin_runtime::CancellationToken) override;
    bool supports(const QString& endpoint) const override;
    plugin_runtime::Task<QStringList> discover(QString endpoint, quint64 settingsRevision,
        std::optional<QByteArray> credentialOverride, plugin_runtime::CancellationToken) override;
    plugin_runtime::Task<ports::GatewayReply> generate(ports::GatewayRequest, std::function<void(QString)>) override;
    plugin_runtime::Task<ports::TokenBudget> measure(ports::GatewayRequest) override;
    plugin_runtime::Task<void> drain();
private:
    template<class T, class Work>
    plugin_runtime::Task<T> launch(plugin_runtime::CancellationToken, Work, std::function<void(QString)> = {});
    bool accepts(const ports::GatewayRequest&) const;
    QString file_;
    ports::ModelRoute route_;
    plugin_runtime::CancellationToken lifetime_;
    plugin_runtime::CancellationSource stopping_;
    plugin_runtime::Promise<void> drained_;
    int active_ = 0;
};
plugin_runtime::Result<void> removeGatewayData(const QString& directory);
}
