#pragma once

#include <loom_ai/reminder_proposal.hpp>
#include <QJsonObject>

namespace loom_ai {

inline constexpr qint64 maximumReminderInstant = 253402300799999LL;
QJsonObject reminderProposalSchema();
std::optional<ports::ReminderProposal> decodeReminderProposal(const QString& response, qint64 nowUtcMs,
                                                            std::optional<qint64> explicitAt = {});

} // namespace loom_ai
