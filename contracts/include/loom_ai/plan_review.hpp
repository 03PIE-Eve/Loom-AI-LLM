#pragma once

#include <loom_ai/planning.hpp>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>

namespace loom_ai::ports {

inline constexpr char planReviewKey[] = "loom.ai.agent.plan-review";

struct PlanReviewScope {
    QString historyId;
    QString conversationId;
    QString workspaceId; // Empty for a conversation without an assigned workspace.
    QString runId;
};

struct PlanReviewDraft {
    PlanReviewScope scope;
    PlanReply plan;
};

enum class PlanReviewChoice { Unspecified, Approve, Reject };

struct PlanReviewDecision {
    QByteArray draftSha256;
    PlanReviewChoice choice = PlanReviewChoice::Unspecified;
};

inline bool validPlanReviewScope(const PlanReviewScope& scope)
{
    const auto validId = [](const QString& value) {
        return !value.isEmpty() && value.size() <= 256 && value == value.trimmed() &&
            std::none_of(value.cbegin(), value.cend(), [](QChar ch) {
                return ch.category() == QChar::Other_Control || ch.category() == QChar::Separator_Line ||
                    ch.category() == QChar::Separator_Paragraph;
            });
    };
    return validId(scope.historyId) && validId(scope.conversationId) && validId(scope.runId) &&
        (scope.workspaceId.isEmpty() || validId(scope.workspaceId));
}

// Cover every ordered step and the exact owner scope. An invalid draft has no digest.
inline QByteArray planReviewDigest(const PlanReviewDraft& draft)
{
    if (!validPlanReviewScope(draft.scope) || !validPlan(draft.plan)) return {};
    QJsonArray steps;
    for (const auto& step : draft.plan.steps) steps.append(step.text);
    const auto& scope = draft.scope;
    const QJsonArray fields{QStringLiteral("loom.ai.plan-review/v1"), scope.historyId, scope.conversationId,
                            scope.workspaceId, scope.runId, steps};
    return QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact),
                                   QCryptographicHash::Sha256).toHex();
}

inline bool matchesPlanReviewDecision(const PlanReviewDraft& draft, const PlanReviewDecision& decision)
{
    if (decision.choice != PlanReviewChoice::Approve && decision.choice != PlanReviewChoice::Reject) return false;
    const auto digest = planReviewDigest(draft);
    return !digest.isEmpty() && digest == decision.draftSha256;
}

class PlanReviewPort {
public:
    virtual ~PlanReviewPort() = default;
    // Generate for an admitted model Run. A successful task returns a frozen draft in the requested scope.
    virtual Task prepare(PlanReviewScope, plugin_runtime::CancellationToken, std::shared_ptr<PlanReviewDraft>) = 0;

    // The session owner provides the saved draft and a current, durably recorded user decision.
    // Completion confirms that decision. The same input can be verified again without model or tool calls.
    virtual Task decide(PlanReviewDraft, PlanReviewDecision, plugin_runtime::CancellationToken) = 0;
};

} // namespace loom_ai::ports
