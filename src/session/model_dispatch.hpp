#pragma once

#include "model_gateway.hpp"
#include <loom_ai/ports.hpp>
#include <QObject>
#include <QSet>

namespace loom_ai {

class ModelDispatch final : public QObject, public ports::ModelPort {
public:
    using Runner = std::function<ModelResult(const ModelRequest&, const Cancelled&, const TextDelta&)>;
    explicit ModelDispatch(QObject* parent = nullptr);
    ModelDispatch(Runner runner, QObject* parent);
    ~ModelDispatch() override;

    void admit(const QString& runId, ModelRequest baseline, QVector<ports::Material> materials,
               QSet<QString> remotelyPermitted, plugin_runtime::CancellationToken stop);
    void release(const QString& runId);
    ModelUsage usage(const QString& runId) const;
    ports::Task generate(ports::ModelStep step, ports::Delta delta,
                         std::shared_ptr<ports::ModelReply> output) override;
    ports::Task shutdown();

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace loom_ai
