#pragma once
#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char materialSourceKey[] = "loom.ai.material-source";

// Optional since 1.2. Only the local owner can authorize a prepared read.
// Consumers keep their opaque ticket private and discard abandoned requests.
class MaterialSourcePort {
public:
    virtual ~MaterialSourcePort() = default;
    virtual plugin_runtime::Result<QString> prepare(const QString& runId, const QString& actionId,
                                                    const Material& metadata) = 0;
    virtual plugin_runtime::Result<Material> checkout(const QString& runId, const QString& actionId,
                                                      const QString& ticket) = 0;
    virtual void discard(const QString& runId, const QString& actionId, const QString& ticket) = 0;
};

} // namespace loom_ai::ports
