#include "reminder_proposal_request.hpp"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTimeZone>
#include <algorithm>

namespace loom_ai {
namespace {
using namespace ports;

QJsonObject choices(QJsonArray strings)
{
    return {{"type", "string"}, {"enum", strings}};
}

QJsonObject variant(const char* name, const char* tag, QJsonObject fields = {}, QJsonArray required = {})
{
    fields.insert(name, choices({tag}));
    required.prepend(name);
    return {{"type", "object"}, {"properties", fields}, {"required", required}, {"additionalProperties", false}};
}

bool plainText(const QString& value, int limit)
{
    return value.size() <= limit && QString::fromUtf8(value.toUtf8()) == value &&
        std::none_of(value.cbegin(), value.cend(), [](QChar c) {
            return c.unicode() < 32 && c != '\t' && c != '\n' && c != '\r';
        });
}

std::optional<qint64> instant(const QString& value)
{
    static const QRegularExpression suffix(QStringLiteral("(?:Z|[+-][0-9]{2}:[0-9]{2})$"));
    if (value.size() > 32 || !suffix.match(value).hasMatch()) return {};
    const auto time = QDateTime::fromString(value, Qt::ISODateWithMs);
    if (!time.isValid()) return {};
    return time.toMSecsSinceEpoch();
}

bool decodeTiming(const QJsonObject& input, qint64 now, ReminderProposal& result)
{
    const auto kind = input.value("kind").toString();
    if (kind == "keep") return true;
    const auto at = input.value("at").toString();
    const auto seconds = input.value("seconds").toInt();
    const auto clock = input.value("time").toString();
    const auto zone = input.value("time_zone").toString();
    const auto days = input.value("weekdays").toArray();
    const auto expression = input.value("expression").toString();
    if (input.contains("seconds") && (seconds < 0 || !input.value("seconds").isDouble() ||
        double(seconds) != input.value("seconds").toDouble())) return false;
    if (result.kind != ReminderProposalKind::Create && result.kind != ReminderProposalKind::Update) return false;
    if (kind == "at" || kind == "after" || kind == "every") {
        if (!clock.isEmpty() || !zone.isEmpty() || !days.isEmpty() || !expression.isEmpty()) return false;
        constexpr qint64 maxInstant = 253402300799999LL;
        if (kind == "at") {
            const auto first = instant(at);
            if (seconds || !first || *first <= now || *first > maxInstant) return false;
            result.edit.timing = ReminderTiming{*first};
        } else {
            if (kind == "after" && result.kind != ReminderProposalKind::Create) return false;
            const qint64 delay = qint64(seconds) * 1000;
            if (!at.isEmpty() || delay <= 0 || delay > maxInstant - now) return false;
            if (kind == "every" && delay < minimumReminderIntervalMs) return false;
            result.edit.timing = ReminderTiming{now + delay, kind == "every" ? delay : 0};
        }
        return true;
    }
    if (!at.isEmpty() || seconds || zone.isEmpty() || zone.size() > 100 ||
        !QTimeZone(zone.toUtf8()).isValid()) return false;

    ReminderCalendarRule rule;
    rule.timeZone = zone;
    if (kind == "cron") {
        if (!clock.isEmpty() || !days.isEmpty() || expression.size() > 120 ||
            expression.simplified().split(' ').size() != 5 || expression.contains('\n') || expression.contains('\r')) return false;
        rule.kind = ReminderCalendarKind::Cron;
        rule.expression = expression.simplified();
    } else {
        if ((kind != "daily" && kind != "weekly") || !expression.isEmpty()) return false;
        const auto time = QTime::fromString(clock, QStringLiteral("HH:mm"));
        if (!time.isValid() || time.toString(QStringLiteral("HH:mm")) != clock) return false;
        rule.kind = kind == "daily" ? ReminderCalendarKind::Daily : ReminderCalendarKind::Weekly;
        rule.hour = time.hour();
        rule.minute = time.minute();
        if ((kind == "daily" && !days.isEmpty()) || (kind == "weekly" && (days.isEmpty() || days.size() > 7))) return false;
        for (const auto& item : days) {
            const auto day = item.toInt();
            if (!item.isDouble() || day < 1 || day > 7 || item.toDouble() != double(day)) return false;
            const auto bit = 1u << (day - 1);
            if (rule.weekdays & bit) return false;
            rule.weekdays |= bit;
        }
    }
    result.edit.timing = ReminderTiming{0, 0, rule};
    return true;
}
}

std::optional<qint64> explicitReminderInstant(const QString& input)
{
    // A date mentioned in the reminder body does not by itself specify when to deliver it.
    static const QRegularExpression timestamp(QStringLiteral(
        "(?:\\b(?:UTC instant|reminder time|scheduled at|scheduled for|due at)|提醒时间(?:设为|为|是)?)\\s*[:：=]?\\s*"
        "(?<timestamp>[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}"
        "(?:\\.[0-9]{1,3})?(?:Z|[+-][0-9]{2}:[0-9]{2}))(?![A-Za-z0-9:+-])"),
        QRegularExpression::CaseInsensitiveOption);
    auto remaining = timestamp.globalMatch(input);
    if (!remaining.hasNext()) return {};
    const auto first = instant(remaining.next().captured("timestamp"));
    if (!first) return {};
    while (remaining.hasNext()) {
        if (instant(remaining.next().captured("timestamp")) != first) return {};
    }
    return first;
}

QJsonObject reminderProposalSchema()
{
    const QJsonObject string{{"type", "string"}}, integer{{"type", "integer"}};
    const QJsonObject weekdays{{"type", "array"}, {"items", integer}};
    const QJsonObject timing{{"type", "object"}, {"oneOf", QJsonArray{
        variant("kind", "keep"),
        variant("kind", "at", {{"at", string}}, {"at"}),
        variant("kind", "after", {{"seconds", integer}}, {"seconds"}),
        variant("kind", "every", {{"seconds", integer}}, {"seconds"}),
        variant("kind", "daily", {{"time", string}, {"time_zone", string}}, {"time", "time_zone"}),
        variant("kind", "weekly", {{"time", string}, {"time_zone", string}, {"weekdays", weekdays}}, {"time", "time_zone", "weekdays"}),
        variant("kind", "cron", {{"expression", string}, {"time_zone", string}}, {"expression", "time_zone"})
    }}};
    return {{"type", "object"}, {"oneOf", QJsonArray{
        variant("operation", "list"),
        variant("operation", "create", {{"title", string}, {"prompt", string}, {"timing", timing}}, {"title", "prompt", "timing"}),
        variant("operation", "update", {{"target", string}, {"title", string}, {"prompt", string}, {"timing", timing}},
                {"target", "title", "prompt"}),
        variant("operation", "cancel", {{"target", string}}, {"target"}),
        variant("operation", "clarify", {{"message", string}}, {"message"})
    }}};
}

std::optional<ports::ReminderProposal> decodeReminderProposal(const QString& response, qint64 now)
{
    if (response.size() > 8192 || now <= 0) return {};
    const auto object = QJsonDocument::fromJson(response.toUtf8()).object();
    if (!object.value("operation").isString() || (object.contains("timing") && !object.value("timing").isObject()))
        return {};
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (it.key() == "timing") continue;
        if ((it.key() != "operation" && it.key() != "target" && it.key() != "title" && it.key() != "prompt" &&
             it.key() != "message") || !it.value().isString()) return {};
    }
    const auto operation = object.value("operation").toString();
    ReminderProposal result;
    if (operation == "list") result.kind = ReminderProposalKind::List;
    else if (operation == "create") result.kind = ReminderProposalKind::Create;
    else if (operation == "update") result.kind = ReminderProposalKind::Update;
    else if (operation == "cancel") result.kind = ReminderProposalKind::Cancel;
    else if (operation != "clarify") return {};
    result.target = object.value("target").toString();
    static const QRegularExpression alias(QStringLiteral("^R[1-9][0-9]{0,2}$"));
    if (result.kind == ReminderProposalKind::List) {
        result.target.clear();
        return result;
    }
    if (result.kind == ReminderProposalKind::Clarify) {
        result.target.clear();
        result.message = object.value("message").toString().trimmed();
        return !result.message.isEmpty() && plainText(result.message, 1024) ? std::optional<ReminderProposal>{result} : std::nullopt;
    }
    if (result.kind == ReminderProposalKind::Cancel)
        return alias.match(result.target).hasMatch() ? std::optional<ReminderProposal>{result} : std::nullopt;

    result.edit.title = object.value("title").toString().trimmed();
    result.edit.prompt = object.value("prompt").toString().trimmed();
    if (!plainText(result.edit.title, 160) || !plainText(result.edit.prompt, 4096) ||
        (object.contains("timing") && !decodeTiming(object.value("timing").toObject(), now, result))) return {};
    const bool hasEdit = !result.edit.title.isEmpty() || !result.edit.prompt.isEmpty() || result.edit.timing.has_value();
    switch (result.kind) {
    case ReminderProposalKind::Create:
        if (!result.target.isEmpty() || result.edit.title.isEmpty() || result.edit.prompt.isEmpty() || !result.edit.timing)
            return {};
        break;
    case ReminderProposalKind::Update:
        if (!alias.match(result.target).hasMatch() || !hasEdit) return {};
        break;
    case ReminderProposalKind::List:
    case ReminderProposalKind::Cancel:
    case ReminderProposalKind::Clarify:
        return {};
    }
    return result;
}

} // namespace loom_ai
