#pragma once
#include "../context_scope.hpp"
#include "model_gateway.hpp"

namespace loom_ai {
inline constexpr int contextSummaryMaxOutputTokens = 1024;

struct ContextSummaryRequest {
    QString conversationId;
    QVector<ContextSummaryTurn> turns;
    ModelConfig config;
    std::optional<ContextSummaryScope> consent;
    QString priorSummary;
};
ContextSummaryScope contextSummaryScope(const ContextSummaryRequest&);

// Construct the same authorized wire request used by the generator. An empty
// error on failure indicates cancellation.
std::optional<ModelRequest> prepareContextSummary(const ContextSummaryRequest&, const Cancelled&, QString& error);

// Synchronous on the caller's worker. The caller owns the immutable request and
// cancellation probe. A completed result contains validated plain text only.
ModelResult summarizeLocalContext(const ContextSummaryRequest&, const Cancelled&);
} // namespace loom_ai
