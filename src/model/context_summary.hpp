#pragma once
#include "../context_scope.hpp"
#include "model_gateway.hpp"

namespace loom_ai {
struct ContextSummaryRequest {
    QString conversationId;
    QVector<ContextSummaryTurn> turns;
    ModelConfig config;
    std::optional<ContextSummaryScope> consent;
};
ContextSummaryScope contextSummaryScope(const ContextSummaryRequest&);

// Synchronous on the caller's worker. The caller owns the immutable request and
// cancellation probe. A completed result contains validated plain text only.
ModelResult summarizeLocalContext(const ContextSummaryRequest&, const Cancelled&);
} // namespace loom_ai
