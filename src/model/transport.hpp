#pragma once

#include "model_gateway.hpp"
#include <QJsonObject>

namespace loom_ai::detail {

std::optional<QJsonArray> serializeChatMessages(const ModelRequest& request, QString& error);
QJsonObject vllmPrompt(const ModelRequest& request, const QJsonArray& messages);
std::optional<QString> decodeSingleStringObject(const QString& text, const QString& key);
ModelResult streamVllm(const QUrl& endpoint, QByteArray body, const Cancelled& cancelled, const TextDelta& onDelta,
                       bool strictToolCalls);
}
