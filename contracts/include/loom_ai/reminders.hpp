#pragma once

#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char reminderKey[] = "loom.ai.harness.reminders";
inline constexpr qint64 minimumReminderIntervalMs = 60 * 1000;

struct ReminderDefinition {
    QString scope, id, conversationId, title, prompt;
    qint64 firstAtUtcMs = 0;
    qint64 intervalMs = 0; // Zero for a one-time reminder.
};

struct ReminderEntry {
    ReminderDefinition definition;
    qint64 nextAtUtcMs = 0;
    qint64 pendingAtUtcMs = 0;
    qint64 lastAcknowledgedAtUtcMs = 0;
    bool cancelled = false;
};

// The caller owns a stable history scope. A pending delivery is keyed by
// (scope, id, pendingAtUtcMs) until it is acknowledged or the reminder is cancelled.
class ReminderPort {
public:
    virtual ~ReminderPort() = default;
    virtual plugin_runtime::Result<void> create(ReminderDefinition) = 0;
    virtual plugin_runtime::Result<QVector<ReminderEntry>> list(const QString& scope) = 0;
    virtual plugin_runtime::Result<void> cancel(const QString& scope, const QString& id) = 0;
    virtual plugin_runtime::Result<void> acknowledge(const QString& scope, const QString& id, qint64 occurrenceAtUtcMs) = 0;
};

} // namespace loom_ai::ports
