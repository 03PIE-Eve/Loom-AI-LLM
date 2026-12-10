#include "context_compaction.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <algorithm>

namespace loom_ai {
namespace {

int coveredTurns(const HistorySubmission& input, const QVector<ContextSummaryTurn>& turns,
                 const std::optional<HistorySummary>& summary)
{
    if (!summary || summary->conversationId != input.conversationId || summary->model != input.model ||
        summary->endpoint != input.endpoint || summary->text.trimmed().isEmpty()) return 0;
    const auto end = std::find_if(turns.cbegin(), turns.cend(), [&](const auto& turn) { return turn.runId == summary->endRunId; });
    if (end == turns.cend()) return 0;
    const int count = int(end - turns.cbegin()) + 1;
    return contextSummaryDigest(input.conversationId, turns.mid(0, count)) == summary->digest ? count : 0;
}

std::optional<ModelTokenBudget> measure(const ModelConfig& config, QVector<ModelMessage> previous, const HistorySubmission& input,
                                        const Cancelled& stop)
{
    ModelRequest request;
    request.config = config;
    request.approvedEndpoint = config.endpoint;
    previous.append({"user", input.prompt});
    request.messages = std::move(previous);
    for (const auto& material : input.materials)
        request.materials.append({material.name, QString::fromUtf8(material.content),
                                  material.allowModelSend && material.approvedEndpoint == input.endpoint});
    if (input.image)
        request.image = ModelImage{input.image->content, input.image->mimeType, input.model, QUrl(input.endpoint)};
    return measureLocalContext(request, stop);
}

}

QVector<ModelMessage> summaryContextMessages(const QVector<ContextSummaryTurn>& turns, int covered, const QString& summary)
{
    QVector<ModelMessage> messages;
    if (covered > 0) {
        const auto content = QJsonDocument(QJsonObject{{"conversation_summary", summary}}).toJson(QJsonDocument::Compact);
        messages.append({"user", QObject::tr("以下是先前问答的摘要，供本轮参考。\n") + QString::fromUtf8(content)});
    }
    for (int i = covered; i < turns.size(); ++i) {
        messages.append({"user", turns.at(i).prompt});
        messages.append({"assistant", turns.at(i).answer});
    }
    return messages;
}

ContextCompactionResult compactContext(const HistorySubmission& input, const QVector<ContextSummaryTurn>& turns,
                                       const std::optional<HistorySummary>& expected, const QVector<ModelMessage>& approvedPrevious,
                                       bool allowAttachedHistoryText, bool imageInputEnabled, const Cancelled& stop)
{
    const ModelConfig config{ModelProvider::Vllm, input.model, QUrl(input.endpoint), imageInputEnabled};
    int covered = coveredTurns(input, turns, expected);
    QString summary = covered ? expected->text : QString{};
    auto previous = summaryContextMessages(turns, covered, summary);
    const bool approved = std::equal(previous.cbegin(), previous.cend(), approvedPrevious.cbegin(), approvedPrevious.cend(),
        [](const ModelMessage& left, const ModelMessage& right) {
            return left.role == right.role && left.content == right.content &&
                left.toolCallId == right.toolCallId && left.toolCalls == right.toolCalls;
        });
    if (!approved)
        return {{}, {}, QObject::tr("待发送的历史已变化。草稿已保留，请重新确认发送范围。")};
    const auto initial = measure(config, previous, input, stop);
    if (stop()) return {};
    if (!initial) {
        const auto error = input.image || !input.materials.isEmpty()
            ? QObject::tr("无法统计包含本轮附件的完整输入。草稿已保留，可关闭自动压缩后重新确认发送。")
            : QObject::tr("无法统计本机模型的上下文。可缩短历史范围、手动压缩或关闭自动压缩后重试。");
        return {{}, {}, error};
    }
    const auto contextLimit = initial->contextLimit;
    const auto responseReserve = std::min(contextSummaryMaxOutputTokens, contextLimit / 4);
    const auto inputBudget = contextLimit - responseReserve;
    auto usedTokens = initial->promptTokens;
    if (usedTokens <= inputBudget) return {};

    const auto tooLong = [] {
        return ContextCompactionResult{{}, {}, QObject::tr("这轮问答仍超出本机模型的上下文预算。请缩短问题或先手动压缩历史。")};
    };
    const auto invalidBudget = [] {
        return ContextCompactionResult{{}, {}, QObject::tr("无法再次核验本机模型的上下文预算。草稿已保留。")};
    };
    if (turns.size() - covered <= 1) return tooLong();
    const auto last = turns.mid(turns.size() - 1);
    const auto irreducible = measure(config, summaryContextMessages(last, 0), input, stop);
    if (stop()) return {};
    if (!irreducible || irreducible->contextLimit != contextLimit) return invalidBudget();
    if (irreducible->promptTokens >= inputBudget) return tooLong();

    ModelUsage usage;
    constexpr int maximumPasses = 3;
    for (int pass = 0; pass < maximumPasses && !stop(); ++pass) {
        int low = 1;
        // Keep the latest complete question and answer, as well as the new prompt.
        int high = turns.size() - covered - 1;
        std::optional<ContextSummaryRequest> candidate;
        while (low <= high && !stop()) {
            const int count = low + (high - low) / 2;
            ContextSummaryRequest request{input.conversationId, turns.mid(covered, count), config, {}, summary};
            request.consent = contextSummaryScope(request);
            QString error;
            const auto prepared = prepareContextSummary(request, stop, error);
            if (stop()) return {};
            if (!prepared) {
                high = count - 1;
                continue;
            }
            const auto budget = measureLocalContext(*prepared, stop);
            if (stop()) return {};
            if (!budget || budget->contextLimit != contextLimit) return invalidBudget();
            if (budget->promptTokens > contextLimit - contextSummaryMaxOutputTokens) {
                high = count - 1;
            } else {
                candidate = std::move(request);
                low = count + 1;
            }
        }
        if (stop()) return {};
        if (!candidate) return tooLong();
        auto generated = summarizeLocalContext(*candidate, stop);
        if (stop()) return {};
        if (generated.status != ModelStatus::Completed)
            return {{}, {}, generated.error.isEmpty() ? QObject::tr("本机模型未完成自动压缩。草稿已保留。") : generated.error};
        ++usage.completedCalls;
        if (generated.usage) {
            ++usage.reportedCalls;
            usage.inputTokens += generated.usage->inputTokens;
            usage.outputTokens += generated.usage->outputTokens;
            usage.totalTokens += generated.usage->totalTokens;
        }
        covered += candidate->turns.size();
        summary = std::move(generated.text);
        previous = summaryContextMessages(turns, covered, summary);
        const auto compacted = measure(config, previous, input, stop);
        if (stop()) return {};
        if (!compacted || compacted->contextLimit != contextLimit) return invalidBudget();
        if (compacted->promptTokens >= usedTokens) return tooLong();
        usedTokens = compacted->promptTokens;
        if (usedTokens <= inputBudget) {
            const auto digest = contextSummaryDigest(input.conversationId, turns.mid(0, covered));
            HistorySummary replacement{input.conversationId, turns.at(covered - 1).runId, std::move(summary),
                                       input.endpoint, input.model, digest};
            return {std::move(previous), HistorySummaryUpdate{std::move(replacement), expected,
                    contextSummaryDigest(input.conversationId, turns), allowAttachedHistoryText,
                    contextCompactionInputDigest(input)}, {}, usage};
        }
    }
    return stop() ? ContextCompactionResult{} : tooLong();
}

}
