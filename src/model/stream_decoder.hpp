#pragma once

#include "model_gateway.hpp"
#include <QByteArray>
#include <QMap>

namespace loom_ai::detail {

// Receives bytes on the worker thread. Decode UTF-8 only after complete SSE records arrive.
class StreamDecoder {
public:
    explicit StreamDecoder(TextDelta delta, bool strictToolCalls = false);
    bool consume(const QByteArray& bytes);
    bool finished() const { return done_; }
    ModelResult result() const;

private:
    bool dispatch();
    bool acceptDelta(const QJsonObject& choice);
    bool fail(QString error);

    TextDelta delta_;
    bool strictToolCalls_;
    QString finishReason_;
    QByteArray pendingLine_;
    QByteArray event_;
    QString text_;
    struct Call { QString id, name, arguments; };
    QMap<int, Call> calls_;
    std::optional<TokenCounts> usage_;
    bool usageInvalid_ = false;
    QString error_;
    qsizetype bytesSeen_ = 0;
    bool done_ = false;
};
}
