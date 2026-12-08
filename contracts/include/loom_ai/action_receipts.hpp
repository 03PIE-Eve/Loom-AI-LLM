#pragma once
#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char actionReceiptsKey[] = "loom.ai.harness.action-receipts";

enum class ActionReceiptStatus { Unknown, Absent, Awaiting, Dispatching, Completed, Denied, Cancelled, Failed };

struct ActionReceipt {
    ActionReceiptStatus status = ActionReceiptStatus::Unknown;
    QString runId, actionId, toolName, generation, materialId;
    QByteArray snapshotSha256, resultSha256; // Lowercase hexadecimal digests.
    QStringList references;
    bool harnessApproved = false;
    bool ownerCheckout = false;
};

// Owner-thread lookup of journal facts. No receipt grants a new tool or model operation.
class ActionReceiptPort {
public:
    virtual ~ActionReceiptPort() = default;
    virtual ActionReceipt lookup(const QString& runId, const QString& actionId) const = 0;
};

} // namespace loom_ai::ports
