#pragma once
#include "../image_input_limits.hpp"
#include "../model_usage.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <functional>
#include <optional>

namespace loom_ai {

namespace ports {
struct WorkflowRunRequest;
struct WorkflowStagePrompt;
}

enum class ModelProvider { Replay, Vllm };
enum class ModelOutput { Text, Plan, ContextSummary, GoalRound, GoalControl, ReminderProposal, ConversationTitle, WorkflowStage };

struct ModelConfig {
    ModelProvider provider = ModelProvider::Replay;
    QString model;
    QUrl endpoint;
    bool imageInputEnabled = false;
};

struct ModelMessage {
    QString role;
    QString content;
    QString toolCallId;
    QJsonArray toolCalls;
};

struct ModelMaterial {
    QString name;
    QString content;
    bool allowModelSend = false;
};

struct ModelImage {
    QByteArray bytes;
    QString mimeType;
    QString approvedModel;
    QUrl approvedEndpoint;
};

struct ModelRequest {
    ModelConfig config;
    QVector<ModelMessage> messages;
    QVector<ModelMaterial> materials;
    QUrl approvedEndpoint;
    QJsonArray tools;
    QStringList materialIds;
    ModelOutput output = ModelOutput::Text;
    std::optional<ModelImage> image;
};

enum class ModelStatus { Completed, Cancelled, Failed };

struct ModelResult {
    ModelStatus status;
    QString error;
    QString text;
    QJsonArray toolCalls;
    std::optional<TokenCounts> usage;
};

struct ModelTokenBudget {
    int promptTokens;
    int contextLimit;
};

using Cancelled = std::function<bool()>;
using TextDelta = std::function<void(const QString&)>;

QUrl defaultVllmEndpoint();
bool isLocalModelEndpoint(const QUrl& endpoint);
QString saveModelCredential(const QUrl& endpoint, const QString& apiKey);
QString clearModelCredential(const QUrl& endpoint);
bool hasModelCredential(const QUrl& endpoint);
QString commitModelSettings(const QUrl& endpoint, const QByteArray& replacement, bool clear,
                            const std::function<QString()>& commit);
ModelResult runModel(const ModelRequest& request, const Cancelled& cancelled, const TextDelta& onDelta);
inline constexpr int maximumConversationTitleCharacters = 64;
bool supportsConversationTitle(const ModelConfig& config);
std::optional<ModelRequest> conversationTitleRequest(const ModelConfig& config, const QString& firstPrompt);
std::optional<QString> decodeConversationTitle(const QString& output);
bool supportsWorkflowStages(const ModelConfig& config);
std::optional<ModelRequest> workflowStageRequest(const ModelConfig&, const ports::WorkflowRunRequest&,
                                                const ports::WorkflowStagePrompt&, const std::optional<QJsonObject>& savedExtraction);
QByteArray workflowStageDigest(const ModelRequest&);
std::optional<QJsonObject> decodeWorkflowStageReply(const ModelRequest&, const ModelResult&);
/** Measures the complete prompt on the approved local vLLM tokenizer, including an authorized current attachment. */
std::optional<ModelTokenBudget> measureLocalContext(const ModelRequest& request, const Cancelled& cancelled);
bool supportsAgentContext(const ModelConfig& config);
/** Measures a fully assembled, already authorized Agent step using the same local vLLM prompt as generation. */
std::optional<ModelTokenBudget> measureAgentContext(const ModelRequest& request, const Cancelled& cancelled);
}
