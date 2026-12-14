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
} // namespace loom_ai
