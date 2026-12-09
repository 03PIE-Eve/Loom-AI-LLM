#include "preset_connection.hpp"
#include "../skill_scope.hpp"
#include <algorithm>

namespace loom_ai {
namespace pr = plugin_runtime;

PresetConnection::PresetConnection(std::function<void()> changed) : changed_(std::move(changed)) {}

pr::Result<void> PresetConnection::mount(pr::Context root)
{
    const auto presets = mountPort(root, ports::agentPresetsKey, &PresetConnection::presets_);
    if (!presets.hasValue()) return presets;
    return mountPort(root, ports::agentPresetPoliciesKey, &PresetConnection::policies_);
}

template<class Port>
pr::Result<void> PresetConnection::mountPort(pr::Context root, const char* key, Binding<Port> PresetConnection::* member)
{
    const auto weak = weak_from_this();
    if (weak.expired()) return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "Missing preset connection owner"));
    pr::Runtime connector([weak, key, member](pr::Context context) {
        auto found = context.consume<Port>({key});
        if (!found.hasValue()) return pr::failedTask(found.error());
        auto binding = context.effect([weak, ref = found.value(), member](pr::EffectSetupContext setup) {
            const auto self = weak.lock();
            if (!self) return pr::failedTask(pr::makeError(pr::ErrorCode::ContextClosing, "Preset connection closed"));
            auto& bound = (*self).*member;
            bound.lifetime = setup.cancellation();
            bound.ref = ref;
            auto cleanup = setup.addCleanup([weak, member] {
                if (const auto self = weak.lock()) {
                    ((*self).*member).ref.reset();
                    if (self->changed_) self->changed_();
                }
                return pr::completedTask();
            });
            if (!cleanup.hasValue()) {
                bound.ref.reset();
                return pr::failedTask(cleanup.error());
            }
            if (self->changed_) self->changed_();
            return pr::completedTask();
        }, key);
        return binding.hasValue() ? pr::completedTask() : pr::failedTask(binding.error());
    }, {pr::ServiceRequirement::of<Port>({key})});
    auto child = root.inject(connector);
    return child.hasValue() ? pr::Result<void>::success() : pr::Result<void>::failure(child.error());
}

bool PresetConnection::available() const
{
    return presets_.ready();
}

bool PresetConnection::acceptsMaterials(const QString& id) const
{
    if (usesOnlyCurrentText(id)) return false; // The LLM owner admits only the current user message.
    if (id.isEmpty()) return true; // AgentPort v1 default.
    if (!policies_.ready()) return id == "materials"; // Published by the 1.1 Agent.
    bool accepts = false;
    const auto access = policies_.ref->withService([&](ports::AgentPresetPoliciesPort& provider) {
        for (const auto& policy : provider.policies()) {
            if (policy.id == id) { accepts = policy.acceptsMaterials; break; }
        }
    });
    return access.hasValue() && accepts;
}

QVector<ports::AgentPreset> PresetConnection::choices() const
{
    QVector<ports::AgentPreset> values;
    if (available())
        presets_.ref->withService([&](ports::AgentPresetPort& port) { values = port.presets(); });
    return values;
}

SkillRoutingAdmission PresetConnection::routing(const QVector<ports::AgentPreset>& visible) const
{
    const auto frozen = routeDirectory(visible);
    const auto weak = weak_from_this();
    const auto token = presets_.lifetime;
    auto current = [weak, token, frozen] {
        const auto self = weak.lock();
        if (!self || token.isCancellationRequested() || !self->available()) return false;
        const auto now = self->choices();
        const bool routing = std::any_of(now.cbegin(), now.cend(), [](const auto& p) { return p.id == "skill-routing"; });
        return routing && sameRouteDirectory(frozen, routeDirectory(now)) && !token.isCancellationRequested();
    };
    return current() ? SkillRoutingAdmission{frozen, std::move(current), {}} : SkillRoutingAdmission{};
}
bool PresetConnection::offers(const QString& presetId) const
{
    const auto current = choices();
    return std::any_of(current.cbegin(), current.cend(), [&](const auto& item) { return item.id == presetId; });
}

ports::Task PresetConnection::start(const QString& presetId, ports::RunInput run, ports::Delta delta,
                                    ports::Update update, std::shared_ptr<ports::AgentReply> reply) const
{
    if (!available()) return pr::failedTask(pr::makeError(pr::ErrorCode::DependencyMissing, "Agent preset service unavailable"));
    return presets_.ref->invoke([input = ports::PresetRunInput{std::move(run), presetId}, delta = std::move(delta),
                         update = std::move(update), reply = std::move(reply)](ports::AgentPresetPort& p) mutable {
        return p.start(std::move(input), std::move(delta), std::move(update), std::move(reply));
    });
}
} // namespace loom_ai
