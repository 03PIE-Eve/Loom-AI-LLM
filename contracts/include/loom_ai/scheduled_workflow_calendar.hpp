#pragma once

#include <loom_ai/reminder_calendar.hpp>

namespace loom_ai::ports {

inline constexpr char scheduledWorkflowCalendarKey[] = "loom.ai.harness.scheduled-workflow-calendar";

struct RecurringWorkflowDefinition {
    QString id, scope, conversationId;
    ReminderCalendarRule rule;
};

struct RecurringWorkflowEntry {
    RecurringWorkflowDefinition definition;
    qint64 firstAtUtcMs = 0, nextAtUtcMs = 0, pendingAtUtcMs = 0, lastAcknowledgedAtUtcMs = 0;
    bool cancelled = false;
};

// One pending slot remains pinned until acknowledged with its exact UTC time.
// The port holds timing only; the originating history handles permission and execution.
class ScheduledWorkflowCalendarPort {
public:
    virtual ~ScheduledWorkflowCalendarPort() = default;
    virtual plugin_runtime::Result<void> create(RecurringWorkflowDefinition) = 0;
    virtual plugin_runtime::Result<QVector<RecurringWorkflowEntry>> list(const QString& scope) = 0;
    virtual plugin_runtime::Result<void> cancel(const QString& scope, const QString& id) = 0;
    virtual plugin_runtime::Result<void> acknowledge(const QString& scope, const QString& id, qint64 occurrenceAtUtcMs) = 0;
};

} // namespace loom_ai::ports
