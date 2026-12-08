#include "workbench_view.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTextBrowser>
#include <iostream>
#include <stdexcept>

using namespace loom::ai::ui;
namespace {
void check(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
template<class T> T* widget(QWidget& owner, const char* name) {
    auto* w = owner.findChild<T*>(name); check(w, name); return w;
}
void exercise()
{
    WorkbenchView page;
    page.show();
    page.setSessions({{"a", "A"}, {"b", "B"}}, "a");
    int changes = 0, sends = 0;
    QString conversation, run, step;
    bool value = false;
    QObject::connect(&page, &WorkbenchView::planStepCheckRequested, &page,
        [&](const QString& c, const QString& r, const QString& s, bool v) {
            ++changes; conversation = c; run = r; step = s; value = v;
        });
    QObject::connect(&page, &WorkbenchView::sendRequested, &page, [&]{ ++sends; });
    Message answer{Message::Kind::Assistant, "- [ ] First\n- [ ] Second"};
    answer.planSteps = {{"plan.step.1", "First"}, {"plan.step.2", "Second", true}};
    page.setTranscript({answer});
    check(page.findChildren<QCheckBox*>("loomAiPlanStep").isEmpty(), "unsettled response cannot be marked");
    answer.runId = "completed";
    page.setTranscript({answer});
    auto boxes = page.findChildren<QCheckBox*>("loomAiPlanStep");
    check(boxes.size() == 2 && boxes[1]->isChecked() && boxes[0]->accessibleName() == "First", "public step projection");
    boxes[0]->click();
    check(changes == 1 && !sends && conversation == "a" && run == "completed" && step == "plan.step.1" && value,
          "tick emits only a user annotation for the originating run and step");
    check(!boxes[0]->isChecked(), "pending storage write does not claim durable success");
    answer.planSteps[0].checked = true;
    page.setTranscript({answer});
    check(widget<QLabel>(page, "loomAiPlanProgress")->text().contains("2 / 2") && changes == 1, "stored tick updates without emitting");
    widget<QPushButton>(page, "loomAiFindToggle")->click();
    widget<QLineEdit>(page, "loomAiTranscriptFind")->setText("second");
    check(widget<QLabel>(page, "loomAiFindCount")->text() == "1/1", "generated checklist stays searchable");
    bool marked = false;
    for (auto* label : page.findChildren<QLabel*>()) if (label->selectedText() == "Second") marked = true;
    check(marked, "actual plan step highlighted");
    widget<QPushButton>(page, "loomAiReport")->click();
    auto* report = widget<QDialog>(page, "loomAiReportPreview");
    check(report->findChild<QTextBrowser*>()->toPlainText().contains("Second"), "generated answer remains available in report");
    report->reject();
    auto* old = page.findChildren<QCheckBox*>("loomAiPlanStep").first();
    page.setSessions({{"a","A"}, {"b","B"}}, "b");
    old->click();
    check(changes == 1 && !sends, "stale row cannot annotate a different conversation");
    page.setTranscript({});
    check(page.findChildren<QCheckBox*>("loomAiPlanStep").isEmpty(), "checklist does not follow the user to the new conversation");
}
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try { exercise(); } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
