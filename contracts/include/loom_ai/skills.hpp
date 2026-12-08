#pragma once

#include <loom_ai/ports.hpp>
#include <QCryptographicHash>
#include <QRegularExpression>

namespace loom_ai::ports {

inline constexpr char skillModelKey[] = "loom.ai.model.skill";
inline constexpr int maxSkillInstructionBytes = 24 * 1024;

inline QString skillCommandName(const QString& presetId)
{
    static const QRegularExpression token(QStringLiteral(
        "\\Askill:([a-zA-Z0-9][a-zA-Z0-9._-]{0,127})@([a-zA-Z0-9.+-]{1,128})#[a-f0-9]{64}\\.[a-f0-9]{64}\\z"));
    return token.match(presetId).captured(1);
}

inline bool isSkillPreset(const QString& presetId)
{
    return !skillCommandName(presetId).isEmpty();
}

inline QByteArray skillInstructionDigest(const QString& instructions)
{
    if (instructions.trimmed().isEmpty() || instructions.contains(QChar::Null)) return {};
    const auto bytes = instructions.toUtf8();
    if (bytes.size() > maxSkillInstructionBytes || QString::fromUtf8(bytes) != instructions) return {};
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

inline QString skillPresetId(const QString& id, const QString& version, const QString& activationHex,
                             const QString& instructions)
{
    const auto digest = skillInstructionDigest(instructions);
    if (digest.isEmpty()) return {};
    const auto token = QStringLiteral("skill:%1@%2#%3.%4").arg(id, version, activationHex, QString::fromLatin1(digest));
    return skillCommandName(token) == id && !id.isEmpty() ? token : QString{};
}

inline bool matchesSkillInstructions(const QString& presetId, const QString& instructions)
{
    const auto digest = skillInstructionDigest(instructions);
    return !digest.isEmpty() && isSkillPreset(presetId) && presetId.endsWith(QString::fromLatin1(digest));
}

// The owner admits only a user-selected Skill version and current prompt to the
// configured model. Activation describes text behavior and carries no tool grant.
class SkillModelPort {
public:
    virtual ~SkillModelPort() = default;
    virtual Task generateWithSkill(QString runId, QString presetId, QString instructions,
                                   plugin_runtime::CancellationToken cancel, Delta delta,
                                   std::shared_ptr<AgentReply> output) = 0;
};

} // namespace loom_ai::ports
