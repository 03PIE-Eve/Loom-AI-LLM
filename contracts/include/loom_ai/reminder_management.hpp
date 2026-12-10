#pragma once

#include <loom_ai/reminder_calendar.hpp>

namespace loom_ai::ports {

inline constexpr char reminderManagementKey[] = "loom.ai.harness.reminder-management";

struct ReminderTiming {
    // Zero for calendar rules. A fixed interval starts at the specified instant.
    qint64 firstAtUtcMs = 0;
    qint64 intervalMs = 0;
    std::optional<ReminderCalendarRule> calendar;
};

struct ReminderEdit {
    QString title, prompt;
    // Keep the pending and future delivery state when only text changes.
    std::optional<ReminderTiming> timing;
};

class ReminderManagementPort {
public:
    virtual ~ReminderManagementPort() = default;
    // The exact scope, conversation, rule and delivery snapshot are compared
    // and mutated in one storage transaction. The reminder identity is kept.
    virtual plugin_runtime::Result<void> update(const ReminderCalendarEntry& expected, ReminderEdit) = 0;
    virtual plugin_runtime::Result<void> cancel(const ReminderCalendarEntry& expected) = 0;
};

} // namespace loom_ai::ports
