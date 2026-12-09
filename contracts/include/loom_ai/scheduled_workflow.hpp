#pragma once

#include <loom_ai/reminders.hpp>

namespace loom_ai::ports {

inline constexpr char scheduledWorkflowKey[] = "loom.ai.harness.scheduled-workflow";

struct ScheduledWorkflowDefinition {
    QString id, scope, conversationId;
    qint64 dueAtUtcMs = 0;
};

struct ScheduledWorkflowEntry {
    ScheduledWorkflowDefinition definition;
    qint64 pendingAtUtcMs = 0, lastAcknowledgedAtUtcMs = 0;
    bool cancelled = false;
};

// Harness delivers timing only. The original history owns the execution grant
// and acknowledges a pending occurrence after committing its local delivery.
class ScheduledWorkflowPort {
public:
    virtual ~ScheduledWorkflowPort() = default;
    virtual plugin_runtime::Result<void> create(ScheduledWorkflowDefinition) = 0;
    virtual plugin_runtime::Result<QVector<ScheduledWorkflowEntry>> list(const QString& scope) = 0;
    virtual plugin_runtime::Result<void> cancel(const QString& scope, const QString& id) = 0;
    virtual plugin_runtime::Result<void> acknowledge(const QString& scope, const QString& id, qint64 occurrenceAtUtcMs) = 0;
};

} // namespace loom_ai::ports
