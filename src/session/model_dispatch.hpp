#pragma once

#include "model_gateway.hpp"
#include <loom_ai/material_source.hpp>
#include <QObject>
#include <QSet>

namespace loom_ai {

class ModelDispatch final : public QObject, public ports::ModelPort, public ports::MaterialSourcePort {
public:
    using Runner = std::function<ModelResult(const ModelRequest&, const Cancelled&, const TextDelta&)>;
    explicit ModelDispatch(QObject* parent = nullptr);
    ModelDispatch(Runner runner, QObject* parent);
    ~ModelDispatch() override;

    void admit(const QString& runId, ModelRequest baseline, QVector<ports::Material> materials,
               QSet<QString> remotelyPermitted, plugin_runtime::CancellationToken stop);
    void release(const QString& runId);
    ModelUsage usage(const QString& runId) const;
    bool approveMaterial(const QString& runId, const QString& actionId, bool allow);
    QString materialApprovalLabel(const QString& runId, const QString& actionId) const;
    plugin_runtime::Result<QString> prepare(const QString& runId, const QString& actionId,
                                            const ports::Material& metadata) override;
    plugin_runtime::Result<ports::Material> checkout(const QString& runId, const QString& actionId,
                                                    const QString& ticket) override;
    void discard(const QString& runId, const QString& actionId, const QString& ticket) override;
    ports::Task generate(ports::ModelStep step, ports::Delta delta,
                         std::shared_ptr<ports::ModelReply> output) override;
    ports::Task shutdown();

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace loom_ai
