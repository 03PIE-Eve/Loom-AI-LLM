#pragma once

#include <loom_ai/ports.hpp>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QSet>
#include <variant>

namespace loom_ai::ports {

inline constexpr char userQuestionKey[] = "loom.ai.agent.user-question";
inline constexpr char userQuestionModelKey[] = "loom.ai.model.user-question";
inline constexpr char userQuestionToolName[] = "ask_user_question";
inline constexpr int maxUserQuestions = 8;
inline constexpr int maxUserQuestionOptions = 16;

struct UserQuestionScope {
    QString historyId;
    QString conversationId;
    QString workspaceId; // Empty for a conversation without an assigned workspace.
    QString runId;
};

struct UserQuestionInput {
    UserQuestionScope scope;
    QString prompt;
};

struct UserQuestionOption {
    QString id;
    QString label;
    QString description;
    bool recommended = false;
};

struct UserQuestion {
    QString id;
    QString prompt;
    QString header;
    QVector<UserQuestionOption> options;
    bool multiSelect = false;
};

struct UserQuestionBatch {
    UserQuestionScope scope;
    int sequence = 0; // Starts at one and advances for each newly issued batch in the same Run.
    QString modelCallId; // The provider's original ask_user_question tool call ID.
    QVector<UserQuestion> questions;
};

struct UserQuestionAnswer {
    QString questionId;
    QStringList optionIds; // In offered order.
    QString customText;
    bool skipped = false;
};

struct UserQuestionSubmission {
    QByteArray batchSha256;
    QVector<UserQuestionAnswer> answers; // One entry per question, in offered order.
};

using UserQuestionResult = std::variant<QString, UserQuestionBatch>; // Final text or a suspended Run.

namespace user_question_detail {

// Use canonical, well-formed text before hashing or transferring it as JSON.
inline bool validText(const QString& text, int limit, bool multiline = false)
{
    if (text.size() > limit || text != text.trimmed()) return false;
    for (int i = 0; i < text.size(); ++i) {
        const auto ch = text.at(i);
        if (ch.isHighSurrogate()) {
            if (++i == text.size() || !text.at(i).isLowSurrogate()) return false;
            continue;
        }
        if (multiline && ch == QLatin1Char('\n')) continue;
        if (ch.isLowSurrogate() || ch.category() == QChar::Other_Control ||
            ch.category() == QChar::Separator_Line || ch.category() == QChar::Separator_Paragraph) return false;
    }
    return true;
}

inline bool validId(const QString& text)
{
    return !text.isEmpty() && validText(text, 256);
}

inline QByteArray hash(const QJsonArray& fields)
{
    return QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact),
                                   QCryptographicHash::Sha256).toHex();
}

} // namespace user_question_detail

inline bool sameUserQuestionScope(const UserQuestionScope& left, const UserQuestionScope& right)
{
    return left.historyId == right.historyId && left.conversationId == right.conversationId &&
        left.workspaceId == right.workspaceId && left.runId == right.runId;
}

inline bool validUserQuestionScope(const UserQuestionScope& scope)
{
    using user_question_detail::validId;
    return validId(scope.historyId) && validId(scope.conversationId) && validId(scope.runId) &&
        (scope.workspaceId.isEmpty() || validId(scope.workspaceId));
}

// The digest identifies exactly the offered batch, including the provider tool call and all display fields.
inline QByteArray userQuestionDigest(const UserQuestionBatch& batch)
{
    using namespace user_question_detail;
    if (!validUserQuestionScope(batch.scope) || batch.sequence < 1 || !validId(batch.modelCallId) ||
        batch.questions.isEmpty() || batch.questions.size() > maxUserQuestions) return {};

    QSet<QString> questionIds;
    QJsonArray questions;
    for (const auto& question : batch.questions) {
        if (!validId(question.id) || questionIds.contains(question.id) ||
            question.prompt.isEmpty() || !validText(question.prompt, 2048, true) || !validText(question.header, 120) ||
            question.options.size() > maxUserQuestionOptions || (question.multiSelect && question.options.isEmpty())) return {};
        questionIds.insert(question.id);

        QSet<QString> optionIds;
        QSet<QString> labels;
        bool hasRecommendation = false;
        QJsonArray options;
        for (const auto& option : question.options) {
            if (!validId(option.id) || optionIds.contains(option.id) || option.label.isEmpty() ||
                labels.contains(option.label) || !validText(option.label, 180) || !validText(option.description, 600, true) ||
                (option.recommended && hasRecommendation)) return {};
            optionIds.insert(option.id);
            labels.insert(option.label);
            hasRecommendation |= option.recommended;
            options.append(QJsonArray{option.id, option.label, option.description, option.recommended});
        }
        questions.append(QJsonArray{question.id, question.prompt, question.header, question.multiSelect, options});
    }
    const auto& scope = batch.scope;
    return hash({QStringLiteral("loom.ai.user-question/v1"), scope.historyId, scope.conversationId, scope.workspaceId,
                 scope.runId, batch.sequence, batch.modelCallId, questions});
}

// A submission has its own digest so the session owner can seal and compare the exact winning answer.
inline QByteArray userQuestionSubmissionDigest(const UserQuestionBatch& batch, const UserQuestionSubmission& submission)
{
    using namespace user_question_detail;
    const auto batchDigest = userQuestionDigest(batch);
    if (batchDigest.isEmpty() || batchDigest != submission.batchSha256 || submission.answers.size() != batch.questions.size()) return {};
    QJsonArray answers;
    for (int i = 0; i < batch.questions.size(); ++i) {
        const auto& question = batch.questions.at(i);
        const auto& answer = submission.answers.at(i);
        const bool hasAnswer = !answer.optionIds.isEmpty() || !answer.customText.isEmpty();
        // Each item either has content or records an explicit skip.
        if (answer.questionId != question.id || answer.skipped == hasAnswer || !validText(answer.customText, 4096, true) ||
            (!question.multiSelect && answer.optionIds.size() + int(!answer.customText.isEmpty()) > 1)) return {};

        int matched = 0;
        for (const auto& option : question.options)
            if (matched < answer.optionIds.size() && option.id == answer.optionIds.at(matched)) ++matched;
        if (matched != answer.optionIds.size()) return {};
        answers.append(QJsonArray{answer.questionId, QJsonArray::fromStringList(answer.optionIds),
                                  answer.customText, answer.skipped});
    }
    return hash({QStringLiteral("loom.ai.user-question-answer/v1"), QString::fromLatin1(batchDigest), answers});
}

// The model sees the original option labels. Scope checks and persistent admission precede this projection.
inline QJsonObject userQuestionToolReply(const UserQuestionBatch& batch, const UserQuestionSubmission& submission)
{
    if (userQuestionSubmissionDigest(batch, submission).isEmpty()) return {};
    QJsonArray answers;
    for (int i = 0; i < batch.questions.size(); ++i) {
        const auto& answer = submission.answers.at(i);
        QJsonArray selected;
        for (const auto& option : batch.questions.at(i).options)
            if (answer.optionIds.contains(option.id)) selected.append(option.label);
        QJsonObject item{{QStringLiteral("id"), answer.questionId}, {QStringLiteral("selected"), selected}};
        if (!answer.customText.isEmpty()) item.insert(QStringLiteral("custom"), answer.customText);
        answers.append(item);
    }
    return {{QStringLiteral("answers"), answers}};
}

class UserQuestionPort {
public:
    virtual ~UserQuestionPort() = default;
    // A result containing a batch has already suspended durably. Waiting does not keep this task live.
    virtual Task start(UserQuestionInput, plugin_runtime::CancellationToken, std::shared_ptr<UserQuestionResult>) = 0;
    // Accept only the matching current checkpoint and a durably committed submission. A duplicate or an
    // uncertain earlier dispatch cannot start another model request. Further suspensions must advance the sequence.
    virtual Task resume(UserQuestionBatch, UserQuestionSubmission, plugin_runtime::CancellationToken,
                        std::shared_ptr<UserQuestionResult>) = 0;
    // Retire the matching pending checkpoint without dispatch. Includes repeats of the same cancellation.
    virtual Task cancel(UserQuestionBatch, plugin_runtime::CancellationToken) = 0;
};

class UserQuestionModelPort {
public:
    virtual ~UserQuestionModelPort() = default;
    // The session owner admits the same scope and ModelStep::runId and the frozen model route. This route
    // accepts no materials. It permits only the registered ask_user_question definition and continuation
    // for the exact admitted calls and durably recorded replies. Invalid input causes no model dispatch.
    virtual Task generate(UserQuestionScope, ModelStep, Delta, std::shared_ptr<ModelReply>) = 0;
};

} // namespace loom_ai::ports
