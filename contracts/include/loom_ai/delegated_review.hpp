#pragma once
#include <loom_ai/ports.hpp>
#include <QCryptographicHash>

namespace loom_ai::ports {
inline constexpr char delegatedReviewKey[] = "loom.ai.model.delegated-review";

// One opaque child identity per parent Run, independent of provider, process and locale.
inline QString delegatedReviewChildId(const QString& parentRunId)
{
    const auto input = QByteArray("loom.ai.delegated-review/v1/") + parentRunId.toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(input, QCryptographicHash::Sha256).toHex());
}

class DelegatedReviewPort {
public:
    virtual ~DelegatedReviewPort() = default;
    virtual Task review(QString parentRunId, QString childId, plugin_runtime::CancellationToken cancel,
                        Delta delta, std::shared_ptr<AgentReply> output) = 0;
};
} // namespace loom_ai::ports
