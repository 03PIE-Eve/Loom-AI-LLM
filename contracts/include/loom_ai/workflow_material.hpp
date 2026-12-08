#pragma once
#include <loom_ai/ports.hpp>

namespace loom_ai::ports {

inline constexpr char workflowMaterialKey[] = "loom.ai.model.workflow-material";
struct WorkflowScope {
    QString taskId;
    Material material; // ID, name and immutable digest. The owner retains the bytes.
};

class WorkflowMaterialPort {
public:
    virtual ~WorkflowMaterialPort() = default;
    virtual plugin_runtime::Result<WorkflowScope> scope(const QString& runId) const = 0;
    virtual plugin_runtime::Result<void> proposeRead(const QString& runId, const QString& actionId) = 0;
    virtual Task summarize(const QString& runId, const QString& receiptRunId, const QString& actionId,
                           Delta delta, std::shared_ptr<AgentReply> output) = 0;
};
} // namespace loom_ai::ports
