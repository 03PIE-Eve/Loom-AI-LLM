#pragma once
#include "history_store.hpp"
#include "workbench_view.hpp"

namespace loom_ai {
QVector<loom::ai::ui::Message> projectTranscript(const QVector<HistoryTurn>& turns, const QVector<HistoryEvent>& events,
                                                const QVector<HistoryDelegatedReview>& reviews = {},
                                                const QVector<HistoryTeamResultLink>& teamResults = {});
}
