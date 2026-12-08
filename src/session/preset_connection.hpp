#pragma once
#include <loom_ai/agent_presets.hpp>
#include <optional>

namespace loom_ai {

// Owned by one LLM root. The optional child binds the provider in the same realm.
class PresetConnection final : public std::enable_shared_from_this<PresetConnection> {
public:
    explicit PresetConnection(std::function<void()> changed);
    plugin_runtime::Result<void> mount(plugin_runtime::Context root);
    bool available() const;
    QVector<ports::AgentPreset> choices() const;
    ports::Task start(const QString& presetId, ports::RunInput run, ports::Delta delta,
                      ports::Update update, std::shared_ptr<ports::AgentReply> reply) const;

private:
    std::function<void()> changed_;
    std::optional<plugin_runtime::ServiceRef<ports::AgentPresetPort>> ref_;
    plugin_runtime::CancellationToken lifetime_;
};

} // namespace loom_ai
