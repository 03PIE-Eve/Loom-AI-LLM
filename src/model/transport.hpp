#pragma once

#include "model_gateway.hpp"

namespace loom_ai::detail {

ModelResult streamVllm(const QUrl& endpoint, QByteArray body, const Cancelled& cancelled, const TextDelta& onDelta);
}
