#pragma once

#include "model_gateway.hpp"

#include <QJsonObject>

namespace loom_ai::detail {

inline QJsonObject chatMessage(const ModelMessage& message)
{
    return {{"role", message.role}, {"content", message.content}};
}

ModelResult streamVllm(const QUrl& endpoint, QByteArray body, const Cancelled& cancelled, const TextDelta& onDelta);
}
