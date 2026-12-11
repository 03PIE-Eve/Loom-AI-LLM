#pragma once

#include <loom_ai/reminder_calendar.hpp>
#include <loom_ai/workflow_template.hpp>

namespace loom::ai::ui {

struct WorkflowScheduleDraft {
    QString templateId, provider, model, endpoint;
    QVector<loom_ai::ports::WorkflowTextField> fields;
    qint64 dueAtUtcMs = 0;
    qint64 expiresAtUtcMs = 0;
    std::optional<loom_ai::ports::ReminderCalendarRule> rule;
    int maxRuns = 1;
};

struct WorkflowScheduleRow {
    QString id, templateLabel, status;
    qint64 nextAtUtcMs = 0;
    std::optional<loom_ai::ports::ReminderCalendarRule> rule;
    int maxRuns = 1;
    int admittedRuns = 0;
    bool cancellable = false;
};

} // namespace loom::ai::ui
