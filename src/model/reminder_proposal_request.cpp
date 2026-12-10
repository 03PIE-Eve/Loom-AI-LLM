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

QJsonObject requiredObject(QJsonObject fields)
{
    QJsonArray keys;
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) keys.append(it.key());
    return {{"type", "object"}, {"properties", fields}, {"required", keys}, {"additionalProperties", false}};
}

QJsonObject choices(QJsonArray strings)
{
    return {{"type", "string"}, {"enum", strings}};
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
    if (input.size() != 7 || !input.value("kind").isString() || !input.value("at").isString() ||
        !input.value("seconds").isDouble() || !input.value("time").isString() ||
        !input.value("time_zone").isString() || !input.value("weekdays").isArray() ||
        !input.value("expression").isString()) return false;

    const auto kind = input.value("kind").toString();
    const auto at = input.value("at").toString();
    const auto seconds = input.value("seconds").toInt(-1);
    const auto clock = input.value("time").toString();
    const auto zone = input.value("time_zone").toString();
    const auto days = input.value("weekdays").toArray();
    const auto expression = input.value("expression").toString();
    if (seconds < 0 || double(seconds) != input.value("seconds").toDouble()) return false;
    if (kind == "keep")
        return at.isEmpty() && !seconds && clock.isEmpty() && zone.isEmpty() && days.isEmpty() && expression.isEmpty();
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

QJsonObject reminderProposalSchema()
{
    const QJsonObject string{{"type", "string"}}, integer{{"type", "integer"}};
    const auto timing = requiredObject({
        {"kind", choices({"keep", "at", "after", "every", "daily", "weekly", "cron"})},
        {"at", string}, {"seconds", integer}, {"time", string}, {"time_zone", string},
        {"weekdays", QJsonObject{{"type", "array"}, {"items", integer}}}, {"expression", string}
    });
    return requiredObject({
        {"operation", choices({"list", "create", "update", "cancel", "clarify"})},
        {"target", string}, {"title", string}, {"prompt", string}, {"message", string}, {"timing", timing}
    });
}

std::optional<ports::ReminderProposal> decodeReminderProposal(const QString& response, qint64 now)
{
    if (response.size() > 8192 || now <= 0) return {};
    const auto object = QJsonDocument::fromJson(response.toUtf8()).object();
    if (object.size() != 6 || !object.value("timing").isObject()) return {};
    for (const char* field : {"operation", "target", "title", "prompt", "message"})
        if (!object.value(field).isString()) return {};
    const auto operation = object.value("operation").toString();
    ReminderProposal result;
    if (operation == "list") result.kind = ReminderProposalKind::List;
    else if (operation == "create") result.kind = ReminderProposalKind::Create;
    else if (operation == "update") result.kind = ReminderProposalKind::Update;
    else if (operation == "cancel") result.kind = ReminderProposalKind::Cancel;
    else if (operation != "clarify") return {};
    result.target = object.value("target").toString();
    result.edit.title = object.value("title").toString().trimmed();
    result.edit.prompt = object.value("prompt").toString().trimmed();
    result.message = object.value("message").toString().trimmed();
    if (!plainText(result.edit.title, 160) || !plainText(result.edit.prompt, 4096) ||
        !plainText(result.message, 1024) || !decodeTiming(object.value("timing").toObject(), now, result)) return {};
    const bool hasEdit = !result.edit.title.isEmpty() || !result.edit.prompt.isEmpty() || result.edit.timing.has_value();
    static const QRegularExpression alias(QStringLiteral("^R[1-9][0-9]{0,2}$"));
    switch (result.kind) {
    case ReminderProposalKind::Create:
        if (!result.target.isEmpty() || result.edit.title.isEmpty() || result.edit.prompt.isEmpty() || !result.edit.timing)
            return {};
        break;
    case ReminderProposalKind::Update:
        if (!alias.match(result.target).hasMatch() || !hasEdit) return {};
        break;
    case ReminderProposalKind::Cancel:
        if (!alias.match(result.target).hasMatch() || hasEdit) return {};
        break;
    case ReminderProposalKind::List:
    case ReminderProposalKind::Clarify:
        if (!result.target.isEmpty() || hasEdit || (result.kind == ReminderProposalKind::Clarify && result.message.isEmpty())) return {};
        break;
    }
    return result;
}

} // namespace loom_ai
