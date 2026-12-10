#pragma once

#include "context_summary.hpp"
#include "history_store.hpp"

namespace loom_ai {

struct ContextCompactionResult {
    QVector<ModelMessage> previous;
    std::optional<HistorySummaryUpdate> summary;
    QString error;
    ModelUsage usage;
};

QVector<ModelMessage> summaryContextMessages(const QVector<ContextSummaryTurn>&, int covered, const QString& summary = {});
ContextCompactionResult compactContext(const HistorySubmission&, const QVector<ContextSummaryTurn>&,
                                       const std::optional<HistorySummary>& expected, const QVector<ModelMessage>& approvedPrevious,
                                       bool allowAttachedHistoryText, bool imageInputEnabled, const Cancelled&);

}
