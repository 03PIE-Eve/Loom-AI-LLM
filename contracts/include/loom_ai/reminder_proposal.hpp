#pragma once

#include <loom_ai/reminder_management.hpp>

namespace loom_ai::ports {

inline constexpr char reminderProposalKey[] = "loom.ai.agent.reminder-proposal";
inline constexpr char reminderProposalModelKey[] = "loom.ai.model.reminder-proposal";

enum class ReminderProposalKind { List, Create, Update, Cancel, Clarify };

struct ReminderProposal {
    ReminderProposalKind kind = ReminderProposalKind::Clarify;
    QString target;
    QString message;
    ReminderEdit edit;
};

// The identifier refers to the session owner's bounded and immutable input.
// Planning can only return a proposal. It has no scheduling authority.
class ReminderProposalPort {
public:
    virtual ~ReminderProposalPort() = default;
    virtual Task propose(QString id, plugin_runtime::CancellationToken, std::shared_ptr<ReminderProposal>) = 0;
};

class ReminderProposalModelPort {
public:
    virtual ~ReminderProposalModelPort() = default;
    virtual Task evaluate(QString id, plugin_runtime::CancellationToken, std::shared_ptr<ReminderProposal>) = 0;
};

} // namespace loom_ai::ports
