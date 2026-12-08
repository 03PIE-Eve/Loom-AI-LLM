#include "plan_checklist.hpp"

#include <QCheckBox>
#include <QFormLayout>
#include <QLabel>
#include <QVariant>

namespace loom::ai::ui {

PlanChecklist::PlanChecklist(const QVector<PlanStep>& steps, const std::function<void(const QString&, bool)>& change,
                             QWidget* parent) : QWidget(parent)
{
    auto* layout = new QFormLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    layout->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
    int done = 0;
    for (const auto& step : steps) if (step.checked) ++done;
    auto* progress = new QLabel(tr("计划进度　%1 / %2").arg(done).arg(steps.size()), this);
    progress->setObjectName("loomAiPlanProgress");
    layout->addRow(progress);
    for (const auto& step : steps) {
        auto* box = new QCheckBox(this);
        box->setObjectName("loomAiPlanStep");
        box->setProperty("stepId", step.id);
        box->setAccessibleName(step.text);
        box->setChecked(step.checked);
        auto* text = new QLabel(step.text, this);
        text->setTextFormat(Qt::PlainText);
        text->setTextInteractionFlags(Qt::TextSelectableByMouse);
        text->setWordWrap(true);
        text->setBuddy(box);
        layout->addRow(box, text);
        if (!plain_.isEmpty()) plain_ += '\n';
        lines_.append({plain_.size(), text});
        plain_ += step.text;
        connect(box, &QCheckBox::clicked, this, [box, id = step.id, checked = step.checked, change](bool value) {
            box->setChecked(checked);
            change(id, value);
        });
    }
}

int PlanChecklist::highlight(int start, int length)
{
    clearHighlight();
    for (const auto& line : lines_) {
        const int pos = start - line.offset;
        if (pos >= 0 && pos < line.label->text().size()) {
            marked_ = line.label;
            marked_->setSelection(pos, length);
            return marked_->mapTo(this, QPoint{}).y();
        }
    }
    return 0;
}

void PlanChecklist::clearHighlight()
{
    if (marked_) marked_->setSelection(0, 0);
    marked_ = nullptr;
}
} // namespace loom::ai::ui
