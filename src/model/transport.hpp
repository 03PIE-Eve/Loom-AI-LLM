#pragma once

#include "model_gateway.hpp"

namespace loom_ai::detail {

std::optional<QJsonArray> serializeChatMessages(const ModelRequest& request, QString& error);
ModelResult streamVllm(const QUrl& endpoint, QByteArray body, const Cancelled& cancelled, const TextDelta& onDelta);
}
