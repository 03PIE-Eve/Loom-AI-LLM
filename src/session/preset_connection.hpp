#pragma once
#include "skill_route.hpp"
#include <loom_ai/preset_policies.hpp>
#include <optional>

namespace loom_ai {

// Owned by one LLM root. The optional child binds the provider in the same realm.
class PresetConnection final : public std::enable_shared_from_this<PresetConnection> {
public:
    explicit PresetConnection(std::function<void()> changed);
    plugin_runtime::Result<void> mount(plugin_runtime::Context root);
    bool available() const;
    bool offers(const QString& presetId) const;
    bool acceptsMaterials(const QString& presetId) const;
    QVector<ports::AgentPreset> choices() const;
    SkillRoutingAdmission routing(const QVector<ports::AgentPreset>& visible) const;
    ports::Task start(const QString& presetId, ports::RunInput run, ports::Delta delta,
                      ports::Update update, std::shared_ptr<ports::AgentReply> reply) const;

private:
    template<class Port> struct Binding {
        std::optional<plugin_runtime::ServiceRef<Port>> ref;
        plugin_runtime::CancellationToken lifetime;
        bool ready() const { return ref.has_value() && !lifetime.isCancellationRequested(); }
    };
    template<class Port> plugin_runtime::Result<void> mountPort(plugin_runtime::Context root, const char* key,
                                                                Binding<Port> PresetConnection::* member);
    std::function<void()> changed_;
    Binding<ports::AgentPresetPort> presets_;
    Binding<ports::AgentPresetPoliciesPort> policies_;
};

} // namespace loom_ai
