#include "preset_connection.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;

PresetConnection::PresetConnection(std::function<void()> changed) : changed_(std::move(changed)) {}

pr::Result<void> PresetConnection::mount(pr::Context root)
{
    const auto weak = weak_from_this();
    if (weak.expired()) return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "Missing preset connection owner"));
    pr::Runtime connector([weak](pr::Context context) {
        auto found = context.consume<ports::AgentPresetPort>({ports::agentPresetsKey});
        if (!found.hasValue()) return pr::failedTask(found.error());
        auto binding = context.effect([weak, ref = found.value()](pr::EffectSetupContext setup) {
            const auto self = weak.lock();
            if (!self) return pr::failedTask(pr::makeError(pr::ErrorCode::ContextClosing, "Preset connection closed"));
            self->lifetime_ = setup.cancellation();
            self->ref_ = ref;
            auto cleanup = setup.addCleanup([weak] {
                if (const auto self = weak.lock()) {
                    self->ref_.reset();
                    if (self->changed_) self->changed_();
                }
                return pr::completedTask();
            });
            if (!cleanup.hasValue()) {
                self->ref_.reset();
                return pr::failedTask(cleanup.error());
            }
            if (self->changed_) self->changed_();
            return pr::completedTask();
        }, "model.agent-presets-connection");
        return binding.hasValue() ? pr::completedTask() : pr::failedTask(binding.error());
    }, {pr::ServiceRequirement::of<ports::AgentPresetPort>({ports::agentPresetsKey})});
    auto child = root.inject(connector);
    return child.hasValue() ? pr::Result<void>::success() : pr::Result<void>::failure(child.error());
}

bool PresetConnection::available() const
{
    return ref_.has_value() && !lifetime_.isCancellationRequested();
}

QVector<ports::AgentPreset> PresetConnection::choices() const
{
    QVector<ports::AgentPreset> values;
    if (available())
        ref_->withService([&](ports::AgentPresetPort& port) { values = port.presets(); });
    return values;
}

ports::Task PresetConnection::start(const QString& presetId, ports::RunInput run, ports::Delta delta,
                                    ports::Update update, std::shared_ptr<ports::AgentReply> reply) const
{
    if (!available()) return pr::failedTask(pr::makeError(pr::ErrorCode::DependencyMissing, "Agent preset service unavailable"));
    return ref_->invoke([input = ports::PresetRunInput{std::move(run), presetId}, delta = std::move(delta),
                         update = std::move(update), reply = std::move(reply)](ports::AgentPresetPort& p) mutable {
        return p.start(std::move(input), std::move(delta), std::move(update), std::move(reply));
    });
}
} // namespace loom_ai
