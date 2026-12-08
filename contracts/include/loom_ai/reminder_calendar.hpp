#pragma once

#include <loom_ai/reminders.hpp>
#include <optional>

namespace loom_ai::ports {

inline constexpr char reminderCalendarKey[] = "loom.ai.harness.reminder-calendar";

enum class ReminderCalendarKind { Daily, Weekly, Cron };

struct ReminderCalendarRule {
    ReminderCalendarKind kind = ReminderCalendarKind::Daily;
    QString timeZone;
    int hour = 0, minute = 0;
    unsigned weekdays = 0; // Monday uses bit 0 through Sunday at bit 6.
    QString expression;
};

struct ReminderCalendarEntry {
    ReminderEntry entry;
    std::optional<ReminderCalendarRule> calendar;
};

class ReminderCalendarPort {
public:
    virtual ~ReminderCalendarPort() = default;
    // firstAtUtcMs and intervalMs are zero on input. The persisted first
    // occurrence and all delivery identifiers use UTC milliseconds.
    virtual plugin_runtime::Result<void> createCalendar(ReminderDefinition, ReminderCalendarRule) = 0;
    // One scoped snapshot containing calendar and existing reminder kinds.
    virtual plugin_runtime::Result<QVector<ReminderCalendarEntry>> listCalendar(const QString& scope) = 0;
};

} // namespace loom_ai::ports
