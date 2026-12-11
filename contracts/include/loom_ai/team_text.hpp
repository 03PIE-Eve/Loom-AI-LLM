#pragma once

#include <loom_ai/skills.hpp>
#include <loom_ai/workflow_template.hpp>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <optional>

namespace loom_ai::ports {

inline constexpr char teamTextKey[] = "loom.ai.agent.team-text.v1";
inline constexpr char teamTextModelKey[] = "loom.ai.model.team-text.v1";
inline constexpr char teamTextDefinitionId[] = "review-and-summary/v1";

enum class TeamTextRole { Reviewer, Summarizer };
enum class TeamTextRoleStatus { Completed, Failed, Cancelled };
enum class TeamTextRoleError { None, Refused, Unavailable, ModelFailed, InvalidReply };

using TeamTextOwner = WorkflowOwner; // runId identifies the original parent Run.

struct TeamTextDefinition {
    QString id;
    QString label;
    QString summarySkillToken;
};

struct TeamTextIdentity {
    TeamTextOwner owner;
    QString definitionId;
    QString summarySkillToken;
    QByteArray inputSha256;
    QByteArray modelBindingSha256;
};

struct TeamTextChild {
    TeamTextIdentity parent;
    TeamTextRole role = TeamTextRole::Reviewer;
    QString childId;
};

struct TeamTextModelRequest {
    TeamTextChild child;
    QString instructions; // Empty for review. Frozen built-in Skill projection for summary.
};

struct TeamTextModelReply {
    TeamTextChild child;
    QString text;
};

struct TeamTextRoleResult {
    TeamTextChild child;
    TeamTextRoleStatus status = TeamTextRoleStatus::Failed;
    TeamTextRoleError error = TeamTextRoleError::None;
    QString text;
};

struct TeamTextResult {
    TeamTextIdentity identity;
    QVector<TeamTextRoleResult> roles; // Reviewer, then Summarizer.
};

inline QString teamTextRoleId(TeamTextRole role)
{
    switch (role) {
    case TeamTextRole::Reviewer: return QStringLiteral("reviewer");
    case TeamTextRole::Summarizer: return QStringLiteral("summarizer");
    }
    return {};
}

namespace team_text_detail {

inline bool validEncoding(const QString& value)
{
    if (value.contains(QChar::Null)) return false;
    const auto bytes = value.toUtf8();
    return QString::fromUtf8(bytes.constData(), bytes.size()) == value;
}

inline bool validText(const QString& value)
{
    return !value.trimmed().isEmpty() && validEncoding(value);
}

inline bool validSummaryToken(const QString& token)
{
    return token.startsWith(QStringLiteral("skill:loom.summary@1.0.0#")) && isSkillPreset(token);
}

inline bool validDigest(const QByteArray& digest)
{
    return digest.size() == 64 && std::all_of(digest.cbegin(), digest.cend(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}

inline bool validIdentityScope(const TeamTextIdentity& identity)
{
    const auto& owner = identity.owner;
    return validWorkflowOwner(owner) && validEncoding(owner.historyId) && validEncoding(owner.conversationId) &&
        validEncoding(owner.workspaceId) && validEncoding(owner.taskId) && validEncoding(owner.runId) &&
        identity.definitionId == QLatin1String(teamTextDefinitionId) && validSummaryToken(identity.summarySkillToken) &&
        validDigest(identity.inputSha256);
}

inline QJsonArray identityScope(const TeamTextIdentity& identity)
{
    const auto& owner = identity.owner;
    return {owner.historyId, owner.conversationId, owner.workspaceId, owner.taskId, owner.runId,
        identity.definitionId, identity.summarySkillToken, QString::fromLatin1(identity.inputSha256)};
}

inline QByteArray hash(const QJsonArray& document)
{
    return QCryptographicHash::hash(QJsonDocument(document).toJson(QJsonDocument::Compact),
                                   QCryptographicHash::Sha256).toHex();
}

inline bool validFailedRoleError(TeamTextRoleError error)
{
    return error == TeamTextRoleError::Refused || error == TeamTextRoleError::Unavailable ||
        error == TeamTextRoleError::ModelFailed || error == TeamTextRoleError::InvalidReply;
}

inline bool validRoleOutcome(const TeamTextRoleResult& result)
{
    switch (result.status) {
    case TeamTextRoleStatus::Completed:
        return result.error == TeamTextRoleError::None && validText(result.text);
    case TeamTextRoleStatus::Failed:
        return validFailedRoleError(result.error) && result.text.isEmpty();
    case TeamTextRoleStatus::Cancelled:
        return result.error == TeamTextRoleError::None && result.text.isEmpty();
    }
    return false;
}

} // namespace team_text_detail

inline bool validTeamTextDefinition(const TeamTextDefinition& definition)
{
    return definition.id == QLatin1String(teamTextDefinitionId) && team_text_detail::validText(definition.label) &&
        team_text_detail::validSummaryToken(definition.summarySkillToken);
}

inline QByteArray teamTextInputDigest(const QString& text)
{
    if (!team_text_detail::validText(text)) return {};
    return team_text_detail::hash({QStringLiteral("loom.ai.team-text-input/v1"), text});
}

// This digest binds the original scope to the exact approved route. A gateway
// separately checks live parent admission and consumes the matching role before dispatch.
inline QByteArray teamTextModelBindingDigest(const TeamTextIdentity& identity, const QString& provider,
                                              const QString& model, const QString& endpoint)
{
    using namespace team_text_detail;
    if (!validIdentityScope(identity) || !validText(provider) || !validText(model) || !validEncoding(endpoint)) return {};
    return hash({QStringLiteral("loom.ai.team-text-route/v1"), identityScope(identity), provider, model, endpoint});
}

inline bool validTeamTextIdentity(const TeamTextIdentity& identity)
{
    return team_text_detail::validIdentityScope(identity) && team_text_detail::validDigest(identity.modelBindingSha256);
}

inline bool sameTeamTextIdentity(const TeamTextIdentity& left, const TeamTextIdentity& right)
{
    const auto& a = left.owner;
    const auto& b = right.owner;
    return a.historyId == b.historyId && a.conversationId == b.conversationId && a.workspaceId == b.workspaceId &&
        a.taskId == b.taskId && a.runId == b.runId && left.definitionId == right.definitionId &&
        left.summarySkillToken == right.summarySkillToken && left.inputSha256 == right.inputSha256 &&
        left.modelBindingSha256 == right.modelBindingSha256;
}

inline QString teamTextChildId(const TeamTextIdentity& parent, TeamTextRole role)
{
    const auto name = teamTextRoleId(role);
    if (name.isEmpty() || !validTeamTextIdentity(parent)) return {};
    return QString::fromLatin1(team_text_detail::hash({QStringLiteral("loom.ai.team-text-child/v1"),
        team_text_detail::identityScope(parent), QString::fromLatin1(parent.modelBindingSha256), name}));
}

inline bool validTeamTextChild(const TeamTextChild& child)
{
    return !child.childId.isEmpty() && child.childId == teamTextChildId(child.parent, child.role);
}

inline bool sameTeamTextChild(const TeamTextChild& left, const TeamTextChild& right)
{
    return left.role == right.role && left.childId == right.childId && sameTeamTextIdentity(left.parent, right.parent);
}

inline bool validTeamTextModelRequest(const TeamTextModelRequest& request)
{
    if (!validTeamTextChild(request.child)) return false;
    return request.child.role == TeamTextRole::Reviewer ? request.instructions.isEmpty() :
        matchesSkillInstructions(request.child.parent.summarySkillToken, request.instructions);
}

inline bool validTeamTextModelReply(const TeamTextChild& expected, const TeamTextModelReply& reply)
{
    return validTeamTextChild(expected) && sameTeamTextChild(expected, reply.child) &&
        team_text_detail::validText(reply.text);
}

inline bool validTeamTextResult(const TeamTextIdentity& expected, const TeamTextResult& result)
{
    if (!validTeamTextIdentity(expected) || !sameTeamTextIdentity(expected, result.identity) || result.roles.size() != 2 ||
        result.roles.at(0).child.role != TeamTextRole::Reviewer || result.roles.at(1).child.role != TeamTextRole::Summarizer)
        return false;
    return std::all_of(result.roles.cbegin(), result.roles.cend(), [&](const TeamTextRoleResult& role) {
        return sameTeamTextIdentity(role.child.parent, result.identity) && validTeamTextChild(role.child) &&
            team_text_detail::validRoleOutcome(role);
    });
}

class TeamTextPort {
public:
    virtual ~TeamTextPort() = default;
    virtual std::optional<TeamTextDefinition> definition() const = 0;

    // Before admission, a refused or cancelled parent fails without writing output.
    // Once admitted, settle both roles after issued work drains, preserving an
    // already completed sibling on failure or cancellation. Parent-level
    // protocol or storage failures fail the Task. Read output only on success.
    virtual Task start(TeamTextIdentity, plugin_runtime::CancellationToken, std::shared_ptr<TeamTextResult>) = 0;
};

class TeamTextModelPort {
public:
    virtual ~TeamTextModelPort() = default;

    // The owner checks the live parent grant, atomically claims the exact role,
    // then builds the wire request from approved current text and frozen route.
    // InvalidArgument rejects malformed requests; ConfigConflict rejects a
    // refused or already claimed role. Cancellation drains issued transport.
    // Success writes a reply echoing the child. Failure leaves output unused.
    // Map OperationCancelled to Cancelled, authorization rejection to Refused,
    // DependencyMissing/ServiceRetiring to Unavailable, and AbiProtocol or a
    // mismatched reply to InvalidReply. Other model failures map to ModelFailed.
    virtual Task generate(TeamTextModelRequest, plugin_runtime::CancellationToken, std::shared_ptr<TeamTextModelReply>) = 0;
};

} // namespace loom_ai::ports
