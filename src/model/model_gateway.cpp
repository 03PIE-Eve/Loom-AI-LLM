#include "model_gateway.hpp"
#include "context_summary.hpp"
#include "reminder_proposal_request.hpp"
#include "transport.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <algorithm>

namespace loom_ai {
namespace {

ModelResult failure(const QString& why) { return {ModelStatus::Failed, why, {}, {}}; }

bool supportedImage(const ModelImage& image)
{
    if (image.bytes.size() > maxModelImageBytes) return false;
    if (image.mimeType == QStringLiteral("image/png")) return image.bytes.startsWith("\x89PNG\r\n\x1a\n");
    if (image.mimeType == QStringLiteral("image/jpeg")) return image.bytes.startsWith("\xff\xd8\xff");
    return false;
}

QJsonObject functionCall(const QString& materialId)
{
    const QJsonObject args{{"materialId", materialId}};
    const QString arguments = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
    return {{"id", "replay-read-1"}, {"type", "function"},
            {"function", QJsonObject{{"name", "read_material"}, {"arguments", arguments}}}};
}

ModelResult replay(const ModelRequest& request, const Cancelled& stopped, const TextDelta& delta)
{
    const auto& last = request.messages.last();
    if (request.output == ModelOutput::Plan) {
        if (!QJsonDocument::fromJson(last.content.toUtf8()).isObject())
            return failure(QStringLiteral("离线重放需要已有的计划 JSON 示例。生成新计划请使用本机模型。"));
        return {ModelStatus::Completed, {}, last.content, {}};
    }
    if (request.output == ModelOutput::GoalRound)
        return failure(QStringLiteral("会话目标需要支持结构化输出的本机模型。"));
    if (request.output == ModelOutput::ReminderProposal)
        return failure(QStringLiteral("提醒管理需要支持结构化输出的本机模型。"));
    if (last.role == "user" && !request.materialIds.isEmpty()) {
        for (const auto& tool : request.tools) {
            if (tool.toObject().value("function").toObject().value("name") == "read_material")
                return {ModelStatus::Completed, {}, {}, QJsonArray{functionCall(request.materialIds.first())}};
        }
    }
    QString reply = last.role == "tool" ? QStringLiteral("离线重放 · 资料读取结果\n") : QStringLiteral("离线重放 · 已收到\n");
    reply += last.content.left(512);
    for (const auto& material : request.materials)
        reply += QStringLiteral("\n\n%1\n%2").arg(material.name, material.content.left(512));

    for (int offset = 0; offset < reply.size(); offset += 8) {
        if (stopped && stopped()) return {ModelStatus::Cancelled, {}, {}, {}};
        if (delta) delta(reply.mid(offset, 8));
        QThread::msleep(15);
    }
    if (stopped && stopped()) return {ModelStatus::Cancelled, {}, {}, {}};
    return {ModelStatus::Completed, {}, reply, {}};
}
}

QUrl defaultVllmEndpoint()
{
    return QUrl(QStringLiteral("http://127.0.0.1:8000/v1/chat/completions"));
}

bool isLocalModelEndpoint(const QUrl& url)
{
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") || url.path().size() < 2 ||
        !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() || url.port(80) <= 0 || url.port(80) > 65535)
        return false;
    const QString host = url.host();
    if (host == "localhost" || host == "::1") return true;
    const auto parts = host.split('.');
    if (parts.size() != 4 || parts.first() != "127") return false;
    for (const auto& part : parts) {
        bool ok = false;
        const auto value = part.toUInt(&ok, 10);
        if (!ok || value > 255 || QString::number(value) != part) return false;
    }
    return true;
}

std::optional<QJsonArray> detail::serializeChatMessages(const ModelRequest& request, QString& error)
{
    const auto reject = [&error](const QString& reason) -> std::optional<QJsonArray> {
        error = reason;
        return std::nullopt;
    };
    if (request.messages.isEmpty()) return reject(QStringLiteral("The conversation is empty."));
    if (request.config.provider != ModelProvider::Replay && request.config.provider != ModelProvider::Vllm)
        return reject(QStringLiteral("Unsupported model provider."));
    if (request.config.provider == ModelProvider::Vllm) {
        if (!isLocalModelEndpoint(request.config.endpoint) || request.config.endpoint != request.approvedEndpoint)
            return reject(QStringLiteral("The local vLLM endpoint has not been approved."));
        if (request.config.model.trimmed().isEmpty()) return reject(QStringLiteral("A model name is required."));
    }
    if (request.image) {
        const auto& image = *request.image;
        if (request.config.provider != ModelProvider::Vllm || !request.config.imageInputEnabled)
            return reject(QStringLiteral("当前模型未启用图片输入。"));
        if (image.approvedModel != request.config.model || image.approvedEndpoint != request.config.endpoint)
            return reject(QStringLiteral("模型或端点已变更，请重新确认图片。"));
        const bool hasToolHistory = std::any_of(request.messages.cbegin(), request.messages.cend(), [](const auto& message) {
            return message.role == "tool" || !message.toolCalls.isEmpty() || !message.toolCallId.isEmpty();
        });
        if (request.output != ModelOutput::Text || request.messages.last().role != "user" || hasToolHistory ||
            !request.materials.isEmpty() || !request.materialIds.isEmpty() || !request.tools.isEmpty())
            return reject(QStringLiteral("图片仅可随本轮直接问答发送。"));
        if (!supportedImage(image)) return reject(QStringLiteral("请选择不超过 4 MiB 的 PNG 或 JPEG 图片。"));
    }
    if (request.output == ModelOutput::ContextSummary && (!request.materials.isEmpty() || !request.materialIds.isEmpty()))
        return reject(QStringLiteral("上下文摘要仅处理会话文本。"));

    QJsonArray messages;
    for (const auto& msg : request.messages) {
        if (msg.role != "system" && msg.role != "user" && msg.role != "assistant" && msg.role != "tool")
            return reject(QStringLiteral("Invalid message role."));
        QJsonObject item{{"role", msg.role}, {"content", msg.content}};
        if (msg.role == "tool") {
            if (msg.toolCallId.isEmpty()) return reject(QStringLiteral("Missing tool call identifier."));
            item.insert("tool_call_id", msg.toolCallId);
        }
        if (!msg.toolCalls.isEmpty()) {
            if (msg.role != "assistant") return reject(QStringLiteral("Unexpected tool calls on message."));
            item.insert("tool_calls", msg.toolCalls);
        }
        messages.append(item);
    }
    QString attachment;
    for (const auto& material : request.materials) {
        if (!material.allowModelSend) return reject(QStringLiteral("Material is not approved for model input."));
        attachment += QStringLiteral("\n\n[%1]\n%2").arg(material.name, material.content);
    }
    if (!attachment.isEmpty()) {
        auto last = messages.last().toObject();
        if (last.value("role") != "user")
            return reject(QStringLiteral("Attach materials to a user message."));
        last.insert("content", last.value("content").toString() + attachment);
        messages.replace(messages.size() - 1, last);
    }
    if (!request.materialIds.isEmpty()) {
        // A tool continuation must preserve the original user prompt including its accepted references.
        int user = messages.size() - 1;
        while (user >= 0 && request.messages.at(user).role != "user") --user;
        if (user < 0) return reject(QStringLiteral("Material references require a user message."));
        auto original = messages.at(user).toObject();
        original.insert("content", original.value("content").toString() +
                        QStringLiteral("\n\nMaterialId: ") + request.materialIds.join(", "));
        messages.replace(user, original);
    }
    if (request.image) {
        const auto& image = *request.image;
        const auto dataUrl = QStringLiteral("data:%1;base64,%2").arg(image.mimeType, QString::fromLatin1(image.bytes.toBase64()));
        auto user = messages.last().toObject();
        user.insert("content", QJsonArray{
            QJsonObject{{"type", "text"}, {"text", request.messages.last().content}},
            QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", dataUrl}}}}
        });
        messages.replace(messages.size() - 1, user);
    }
    return messages;
}

ModelResult runModel(const ModelRequest& input, const Cancelled& stopped, const TextDelta& delta)
{
    const ModelRequest request = input;
    if (stopped && stopped()) return {ModelStatus::Cancelled, {}, {}, {}};
    QString error;
    const auto messages = detail::serializeChatMessages(request, error);
    if (!messages) return failure(error);
    if (request.config.provider == ModelProvider::Replay) return replay(request, stopped, delta);
    QJsonObject payload{{"messages", *messages}, {"model", request.config.model}, {"stream", true},
                        {"stream_options", QJsonObject{{"include_usage", true}}}};
    if (!request.tools.isEmpty()) payload.insert("tools", request.tools);
    if (request.output == ModelOutput::Plan) {
        const QJsonObject step{{"type","object"}, {"additionalProperties",false}, {"required",QJsonArray{"text"}},
            {"properties",QJsonObject{{"text",QJsonObject{{"type","string"}}}}}};
        const QJsonObject schema{{"type","object"}, {"additionalProperties",false}, {"required",QJsonArray{"steps"}},
            {"properties",QJsonObject{{"steps",QJsonObject{{"type","array"}, {"minItems",1}, {"maxItems",12}, {"items",step}}}}}};
        payload.insert("response_format", QJsonObject{{"type","json_schema"},
            {"json_schema", QJsonObject{{"name","loom_plan"}, {"strict",true}, {"schema",schema}}}});
        payload.insert("max_tokens", 1600);
    } else if (request.output == ModelOutput::ContextSummary) {
        const QJsonObject schema{{"type","object"}, {"additionalProperties",false}, {"required",QJsonArray{"summary"}},
            {"properties",QJsonObject{{"summary",QJsonObject{{"type","string"}}}}}};
        payload.insert("response_format", QJsonObject{{"type","json_schema"},
            {"json_schema",QJsonObject{{"name","loom_context_summary"}, {"strict",true}, {"schema",schema}}}});
        payload.insert("max_tokens", contextSummaryMaxOutputTokens);
    } else if (request.output == ModelOutput::ReminderProposal) {
        payload.insert("response_format", QJsonObject{{"type", "json_schema"},
            {"json_schema", QJsonObject{{"name", "loom_reminder_proposal"}, {"strict", true}, {"schema", reminderProposalSchema()}}}});
        payload.insert("max_tokens", 1024);
    } else if (request.output == ModelOutput::GoalRound) {
        const QJsonObject disposition{{"type", "string"}, {"enum", QJsonArray{"continue", "complete", "blocked"}}};
        const QJsonObject fields{{"report", QJsonObject{{"type", "string"}}}, {"disposition", disposition}};
        const QJsonObject schema{{"type", "object"}, {"additionalProperties", false},
            {"required", QJsonArray{"report", "disposition"}}, {"properties", fields}};
        payload.insert("response_format", QJsonObject{{"type", "json_schema"},
            {"json_schema", QJsonObject{{"name", "loom_goal_round"}, {"strict", true}, {"schema", schema}}}});
        payload.insert("max_tokens", 2048);
    }
    return detail::streamVllm(request.config.endpoint, QJsonDocument(payload).toJson(QJsonDocument::Compact), stopped, delta);
}
}
