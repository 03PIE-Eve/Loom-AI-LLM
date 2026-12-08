#pragma once
#include <loom_ai/ports.hpp>
#include <QSet>

namespace loom_ai::ports {
inline constexpr char planningKey[] = "loom.ai.model.plan";
struct PlanItem { QString text; };
struct PlanReply { QVector<PlanItem> steps; };
inline bool validPlan(const PlanReply& plan)
{
    if (plan.steps.isEmpty() || plan.steps.size() > 12) return false;
    QSet<QString> unique;
    for (const auto& item : plan.steps) {
        const auto& text = item.text;
        if (text.isEmpty() || text.size() > 240 || text != text.trimmed() || unique.contains(text)) return false;
        for (const auto ch : text)
            if (ch.category() == QChar::Other_Control || ch.category() == QChar::Separator_Line ||
                ch.category() == QChar::Separator_Paragraph) return false;
        unique.insert(text);
    }
    return true;
}
class PlanningPort {
public:
    virtual ~PlanningPort() = default;
    virtual Task plan(const QString& runId, plugin_runtime::CancellationToken cancel, std::shared_ptr<PlanReply>) = 0;
};
} // namespace loom_ai::ports
