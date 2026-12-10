#pragma once

#include <loom_ai/reminder_proposal.hpp>
#include <QJsonObject>

namespace loom_ai {

QJsonObject reminderProposalSchema();
std::optional<qint64> explicitReminderInstant(const QString& input);
std::optional<ports::ReminderProposal> decodeReminderProposal(const QString& response, qint64 nowUtcMs);

} // namespace loom_ai
