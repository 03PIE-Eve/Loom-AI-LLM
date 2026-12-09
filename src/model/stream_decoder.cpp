#include "stream_decoder.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <limits>
#include <utility>

namespace loom_ai::detail {
namespace {
std::optional<qint64> tokenCount(const QJsonValue& value)
{
    if (!value.isDouble()) return {};
    const double n = value.toDouble();
    if (!(n >= 0 && n <= std::numeric_limits<int>::max()) || n != static_cast<qint64>(n)) return {};
    return static_cast<qint64>(n);
}

std::optional<TokenCounts> parseUsage(const QJsonObject& usage)
{
    const auto input = tokenCount(usage.value("prompt_tokens"));
    const auto output = tokenCount(usage.value("completion_tokens"));
    const auto total = tokenCount(usage.value("total_tokens"));
    if (!input || !output || !total || *input + *output != *total) return {};
    return TokenCounts{*input, *output, *total};
}
}

StreamDecoder::StreamDecoder(TextDelta delta) : delta_(std::move(delta)) {}

bool StreamDecoder::fail(QString error)
{
    error_ = std::move(error);
    return false;
}

bool StreamDecoder::consume(const QByteArray& bytes)
{
    if (!error_.isEmpty()) return false;
    if (done_) return true;
    bytesSeen_ += bytes.size();
    if (bytesSeen_ > 32 * 1024 * 1024)
        return fail(QStringLiteral("Model stream exceeds the size limit."));

    pendingLine_ += bytes;
    int offset = 0;
    for (;;) {
        const int newline = pendingLine_.indexOf('\n', offset);
        if (newline < 0) break;
        auto line = pendingLine_.mid(offset, newline - offset);
        offset = newline + 1;
        if (line.endsWith('\r')) line.chop(1);
        if (line.isEmpty()) {
            if (!event_.isEmpty() && !dispatch()) return false;
            if (done_) break;
        } else if (line.startsWith("data:")) {
            const int start = line.startsWith("data: ") ? 6 : 5;
            event_.append(line.constData() + start, line.size() - start);
            event_ += '\n';
        }
    }
    pendingLine_.remove(0, offset);
    return true;
}

bool StreamDecoder::dispatch()
{
    QByteArray event;
    event.swap(event_);
    if (event.trimmed() == "[DONE]") {
        done_ = true;
        return true;
    }
    const auto doc = QJsonDocument::fromJson(event);
    if (!doc.isObject() || doc.object().contains("error"))
        return fail(QStringLiteral("Invalid or unsuccessful model stream."));
    const auto choices = doc.object().value("choices");
    if (!choices.isArray())
        return fail(QStringLiteral("Missing choices in model stream."));
    const auto usage = doc.object().value("usage");
    if (!usageInvalid_ && !usage.isUndefined() && !usage.isNull()) {
        const auto values = parseUsage(usage.toObject());
        if (!values || (usage_ && (usage_->inputTokens != values->inputTokens ||
                                  usage_->outputTokens != values->outputTokens))) {
            usage_.reset();
            usageInvalid_ = true;
        } else {
            usage_ = values;
        }
    }
    for (const auto& value : choices.toArray()) {
        const auto choice = value.toObject();
        if (choice.value("index").toInt(0) == 0 && !acceptDelta(choice)) return false;
    }
    return true;
}

bool StreamDecoder::acceptDelta(const QJsonObject& choice)
{
    const QString finish = choice.value("finish_reason").toString();
    if (!finish.isEmpty() && finish != "stop" && finish != "tool_calls")
        return fail(QStringLiteral("The model ended the answer before completion."));
    const auto delta = choice.value("delta");
    if (!delta.isObject()) return fail(QStringLiteral("Invalid model delta."));
    const auto content = delta.toObject().value("content").toString();
    if (!content.isEmpty()) {
        text_ += content;
        if (delta_) delta_(content);
    }
    for (const auto& value : delta.toObject().value("tool_calls").toArray()) {
        const auto part = value.toObject();
        if (part.contains("type") && !part.value("type").isNull() && part.value("type") != "function")
            return fail(QStringLiteral("Unsupported model tool call type."));
        const int index = part.value("index").toInt(-1);
        if (index < 0 || index >= 128)
            return fail(QStringLiteral("Invalid model tool call index."));
        auto& call = calls_[index];
        const auto fn = part.value("function").toObject();
        call.id += part.value("id").toString();
        call.name += fn.value("name").toString();
        call.arguments += fn.value("arguments").toString();
    }
    return true;
}

ModelResult StreamDecoder::result() const
{
    if (!error_.isEmpty()) return {ModelStatus::Failed, error_, {}, {}};
    if (!done_) return {ModelStatus::Failed, QStringLiteral("The model stream was interrupted."), {}, {}};
    if (text_.isEmpty() && calls_.isEmpty())
        return {ModelStatus::Failed, QStringLiteral("The model returned an empty answer."), {}, {}};
    QJsonArray tools;
    for (const auto& call : calls_) {
        if (call.id.isEmpty() || call.name.isEmpty() || !QJsonDocument::fromJson(call.arguments.toUtf8()).isObject())
            return {ModelStatus::Failed, QStringLiteral("Incomplete model tool call."), {}, {}};
        tools.append(QJsonObject{{"id", call.id}, {"type", "function"},
            {"function", QJsonObject{{"name", call.name}, {"arguments", call.arguments}}}});
    }
    return {ModelStatus::Completed, {}, text_, tools, usage_};
}
}
