#pragma once

#include <loom_ai/team_text.hpp>

namespace loom_ai::ports {

inline constexpr char teamTextBoardKey[] = "loom.ai.agent.team-text-board.v1";

enum class TeamTextBoardSource { Live, Receipt };

struct TeamTextBoardRole {
    TeamTextChild child;
    WorkflowMemberState member;
};

struct TeamTextBoardSnapshot {
    TeamTextIdentity identity;
    TeamTextBoardSource source = TeamTextBoardSource::Live;
    QVector<TeamTextBoardRole> roles; // Reviewer, then Summarizer.
};

inline bool validTeamTextBoard(const TeamTextIdentity& expected, const TeamTextBoardSnapshot& snapshot)
{
    using Source = TeamTextBoardSource;
    if (!validTeamTextIdentity(expected) || !sameTeamTextIdentity(expected, snapshot.identity) ||
        (snapshot.source != Source::Live && snapshot.source != Source::Receipt) || snapshot.roles.size() != 2 ||
        snapshot.roles.at(0).child.role != TeamTextRole::Reviewer || snapshot.roles.at(1).child.role != TeamTextRole::Summarizer ||
        snapshot.roles.at(0).member.id == snapshot.roles.at(1).member.id) return false;

    return std::all_of(snapshot.roles.cbegin(), snapshot.roles.cend(), [&](const TeamTextBoardRole& role) {
        const auto& member = role.member;
        if (!sameTeamTextIdentity(expected, role.child.parent) || !validTeamTextChild(role.child) ||
            !validWorkflowId(member.id) || !team_text_detail::validEncoding(member.id) ||
            !validWorkflowId(member.label) || !team_text_detail::validEncoding(member.label)) return false;

        switch (member.status) {
        case WorkflowStatus::Pending:
        case WorkflowStatus::Running: return snapshot.source == Source::Live;
        case WorkflowStatus::Completed:
        case WorkflowStatus::Failed:
        case WorkflowStatus::Cancelled: return true;
        case WorkflowStatus::Interrupted: return snapshot.source == Source::Receipt;
        }
        return false;
    });
}

class TeamTextBoardPort {
public:
    virtual ~TeamTextBoardPort() = default;

    // Inspect never admits a Run or calls a model. It returns the current Wuwe
    // state or the sealed receipt for the exact original identity. Recovery
    // may seal unfinished roles left by an earlier process. Pending
    // means the role is assigned and unclaimed, while Running means the role
    // has been claimed. Receipt snapshots contain only terminal role states.
    // A successful query with no visible record returns std::nullopt. Malformed
    // requests and cancellation fail the Task without changing the output.
    virtual Task inspect(TeamTextIdentity, plugin_runtime::CancellationToken,
                         std::shared_ptr<std::optional<TeamTextBoardSnapshot>>) = 0;
};

} // namespace loom_ai::ports
