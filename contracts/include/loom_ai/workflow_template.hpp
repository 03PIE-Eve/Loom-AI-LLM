#pragma once
#include <loom_ai/ports.hpp>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <algorithm>

namespace loom_ai::ports {
inline constexpr char workflowTemplateKey[] = "loom.ai.agent.workflow-template.v1";
inline constexpr char workflowStageModelKey[] = "loom.ai.model.workflow-stage.v1";

struct WorkflowTemplateField {
    QString id;
    QString label;
};

struct WorkflowTemplateDefinition {
    QString id; // Versioned. A changed graph or input definition gets a new ID.
    QString label;
    QVector<WorkflowTemplateField> fields;
};

struct WorkflowOwner {
    QString historyId;
    QString conversationId;
    QString workspaceId; // The actual workspace. Empty for an unassigned conversation.
    QString taskId;
    QString runId;
};

struct WorkflowRunIdentity {
    WorkflowOwner owner;
    QString templateId;
    QByteArray inputSha256;
    QByteArray modelBindingSha256; // Opaque authorization and frozen model route from the session owner.
};

struct WorkflowTextField {
    QString id;
    QString text;
};

struct WorkflowRunRequest {
    WorkflowRunIdentity identity;
    QVector<WorkflowTextField> fields; // Only the approved text, in template field order.
};

enum class WorkflowStatus { Pending, Running, Completed, Failed, Cancelled, Interrupted };

struct WorkflowMemberState {
    QString id; // Stable within the stage.
    QString label;
    WorkflowStatus status = WorkflowStatus::Pending;
};

struct WorkflowStageState {
    QString id; // Stable within the template version.
    QString label;
    WorkflowStatus status = WorkflowStatus::Pending;
    QVector<WorkflowMemberState> members;
};

struct WorkflowRunSnapshot {
    WorkflowRunIdentity identity;
    WorkflowStatus status = WorkflowStatus::Pending;
    QVector<WorkflowStageState> stages; // Complete ordered snapshot, including pending stages.
    QString report; // Only set for a completed run.
};

inline bool validWorkflowId(const QString& value)
{
    return !value.isEmpty() && value.size() <= 256 && value == value.trimmed() &&
        std::none_of(value.cbegin(), value.cend(), [](QChar ch) {
            return ch.category() == QChar::Other_Control || ch.category() == QChar::Separator_Line ||
                ch.category() == QChar::Separator_Paragraph;
        });
}

inline bool validWorkflowOwner(const WorkflowOwner& owner)
{
    return validWorkflowId(owner.historyId) && validWorkflowId(owner.conversationId) &&
        validWorkflowId(owner.taskId) && validWorkflowId(owner.runId) &&
        (owner.workspaceId.isEmpty() || validWorkflowId(owner.workspaceId));
}

inline bool validWorkflowIdentity(const WorkflowRunIdentity& identity)
{
    const auto isDigest = [](const QByteArray& digest) {
        return digest.size() == 64 && std::all_of(digest.cbegin(), digest.cend(), [](char value) {
            return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
        });
    };
    return validWorkflowOwner(identity.owner) && validWorkflowId(identity.templateId) &&
        isDigest(identity.inputSha256) && isDigest(identity.modelBindingSha256);
}

inline bool sameWorkflowIdentity(const WorkflowRunIdentity& left, const WorkflowRunIdentity& right)
{
    return left.owner.historyId == right.owner.historyId && left.owner.conversationId == right.owner.conversationId &&
        left.owner.workspaceId == right.owner.workspaceId && left.owner.taskId == right.owner.taskId &&
        left.owner.runId == right.owner.runId &&
        left.templateId == right.templateId && left.inputSha256 == right.inputSha256 &&
        left.modelBindingSha256 == right.modelBindingSha256;
}

inline QByteArray workflowInputDigest(const QString& templateId, const QVector<WorkflowTextField>& fields)
{
    if (!validWorkflowId(templateId) || fields.isEmpty()) return {};
    QStringList fieldIds;
    QJsonArray values;
    for (const auto& field : fields) {
        if (!validWorkflowId(field.id) || field.text.trimmed().isEmpty() || fieldIds.contains(field.id)) return {};
        fieldIds.append(field.id);
        values.append(QJsonArray{field.id, field.text});
    }
    const QJsonArray document{QStringLiteral("loom.ai.workflow-input/v1"), templateId, values};
    return QCryptographicHash::hash(QJsonDocument(document).toJson(QJsonDocument::Compact),
                                   QCryptographicHash::Sha256).toHex();
}

inline bool validWorkflowRequest(const WorkflowRunRequest& request)
{
    return validWorkflowIdentity(request.identity) &&
        request.identity.inputSha256 == workflowInputDigest(request.identity.templateId, request.fields);
}

using WorkflowChanged = std::function<void(const WorkflowRunSnapshot&)>;

class WorkflowTemplatePort {
public:
    virtual ~WorkflowTemplatePort() = default;
    virtual QVector<WorkflowTemplateDefinition> templates() const = 0;

    // Start creates a new checkpoint. Resume requires the same original owner, input and authorization.
    // Each returns the persisted outcome; intermediate callbacks contain only public state.
    virtual Task start(WorkflowRunRequest, plugin_runtime::CancellationToken, WorkflowChanged,
                       std::shared_ptr<WorkflowRunSnapshot>) = 0;
    virtual Task resume(WorkflowRunRequest, plugin_runtime::CancellationToken, WorkflowChanged,
                        std::shared_ptr<WorkflowRunSnapshot>) = 0;

    // Inspect performs no model work. Cancel ends execution and commits the final status before success.
    virtual Task inspect(WorkflowRunIdentity, std::shared_ptr<WorkflowRunSnapshot>) = 0;
    virtual Task cancel(WorkflowRunIdentity, std::shared_ptr<WorkflowRunSnapshot>) = 0;
};

struct WorkflowStagePrompt {
    WorkflowRunIdentity identity;
    QString stageId;
    int attempt = 0; // Positive dispatch identity within the stage. A deliberate retry uses a new attempt.
    QString instruction; // Template-authored instruction, separate from untrusted input values.
    QJsonObject input; // Only data authorized for this stage, including committed prerequisite output.
};

class WorkflowStageModelPort {
public:
    virtual ~WorkflowStageModelPort() = default;
    // The session owner verifies the original Run, frozen model binding and stage scope for every call.
    // The provider returns one structured object on the authorized model route.
    virtual Task generate(WorkflowStagePrompt, plugin_runtime::CancellationToken, std::shared_ptr<QJsonObject>) = 0;
};
} // namespace loom_ai::ports
