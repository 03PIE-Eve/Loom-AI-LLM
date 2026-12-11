#include "installed_plan_review.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
const auto agentModule = QStringLiteral("org.loom.ai.agent");
const auto workspaceA = QStringLiteral("review-workspace-a");
const auto workspaceB = QStringLiteral("review-workspace-b");

struct ReviewCase {
    QString conversation, workspace, prompt;
    QStringList steps;
};

const ReviewCase approved{QStringLiteral("review-approve"), workspaceA,
    QStringLiteral("Prepare the APPROVAL-FIXTURE checklist."),
    {QStringLiteral("Identify the green binder"), QStringLiteral("Count the three labels"),
     QStringLiteral("Draft the handoff note")}};
const ReviewCase rejected{QStringLiteral("review-reject"), workspaceB,
    QStringLiteral("Prepare the REJECTION-FIXTURE checklist."),
    {QStringLiteral("Identify the amber folder"), QStringLiteral("Record the cabinet number")}};
const ReviewCase moved{QStringLiteral("review-move"), workspaceA,
    QStringLiteral("Prepare the MOVED-FIXTURE checklist."),
    {QStringLiteral("Find the purple shelf"), QStringLiteral("Write its aisle number")}};

QTreeWidgetItem* findSession(QTreeWidget* tree, const QString& id)
{
    for (QTreeWidgetItemIterator row(tree); *row; ++row)
        if ((*row)->data(0, Qt::UserRole).toString() == id) return *row;
    return nullptr;
}

void chooseConversation(const InstalledHost& host, const ReviewCase& review, const QString& workspace)
{
    auto* picker = control<QComboBox>(host, "loomAiWorkspace");
    until([&] { return picker->findData(workspace) >= 0; }, "the fixture workspace did not load");
    if (picker->currentData().toString() != workspace) {
        const int index = picker->findData(workspace);
        picker->setCurrentIndex(index);
        verify(QMetaObject::invokeMethod(picker, "activated", Qt::DirectConnection, Q_ARG(int, index)),
               "selection did not reach the workspace catalog");
    }
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    QTreeWidgetItem* row = nullptr;
    until([&] {
        row = findSession(tree, review.conversation);
        return row && row->data(0, Qt::UserRole + 4).toString() == workspace;
    }, "the fixture conversation was absent from its workspace");
    tree->setCurrentItem(row);
}

QString numberedSteps(const QStringList& steps)
{
    QStringList lines;
    for (int i = 0; i < steps.size(); ++i) lines.append(QStringLiteral("%1. %2").arg(i + 1).arg(steps[i]));
    return lines.join('\n');
}

QWidget* visibleReview(const InstalledHost& host, const ReviewCase& review)
{
    const auto expected = numberedSteps(review.steps);
    for (auto* panel : host.chat()->findChildren<QWidget*>("loomAiPlanReview")) {
        const auto* draft = panel->findChild<QPlainTextEdit*>("loomAiPlanReviewSteps");
        if (panel->isVisible() && draft && draft->isReadOnly() && draft->toPlainText().trimmed() == expected) return panel;
    }
    return nullptr;
}

bool available(QWidget* panel, const char* name)
{
    auto* button = panel ? panel->findChild<QPushButton*>(name) : nullptr;
    return button && button->isVisible() && button->isEnabled();
}

bool isFinal(QWidget* panel)
{
    return panel && !panel->findChild<QPushButton*>("loomAiApprovePlanReview") &&
           !panel->findChild<QPushButton*>("loomAiRejectPlanReview") &&
           !panel->findChild<QPushButton*>("loomAiContinuePlanReview");
}

QWidget* waitForDraft(const InstalledHost& host, const ReviewCase& review, bool actionable)
{
    QWidget* panel = nullptr;
    until([&] {
        panel = visibleReview(host, review);
        return panel && available(panel, "loomAiApprovePlanReview") == actionable &&
               available(panel, "loomAiRejectPlanReview") == actionable;
    }, "the installed plan review did not show the exact scoped draft and expected decisions");
    return panel;
}

QStringList checklist(const InstalledHost& host)
{
    QStringList steps;
    for (auto* check : host.chat()->findChildren<QCheckBox*>("loomAiPlanStep")) {
        if (check->isVisible()) {
            verify(!check->isChecked(), "plan approval marked proposed work as already completed");
            steps.append(check->accessibleName());
        }
    }
    return steps;
}

void draftPlan(InstalledHost& host, const ReviewCase& review)
{
    chooseConversation(host, review, review.workspace);
    auto* mode = control<QComboBox>(host, "loomAiMode");
    until([&] { return mode->isVisible() && mode->isEnabled() && mode->count() > 1; },
          "installing only LLM and Agent did not make the reviewed plan mode available");
    mode->setCurrentIndex(1);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return presets->isVisible() && presets->findData(QStringLiteral("plan-review")) >= 0; },
          "the installed Agent did not advertise its reviewed plan preset");
    presets->setCurrentIndex(presets->findData(QStringLiteral("plan-review")));
    submit(host, review.prompt, true);
    waitForDraft(host, review, true);
    verify(checklist(host).isEmpty(), "the pending review already published an operative checklist");
}

void lateClick(const QPointer<QPushButton>& button)
{
    if (button) {
        verify(!button->isVisible(), "the replaced review still showed an old decision button");
        verify(QMetaObject::invokeMethod(button, "clicked", Qt::DirectConnection, Q_ARG(bool, false)),
               "could not exercise a delayed decision signal");
    }
}

void decidePlans(InstalledHost& host, const QDir& evidence)
{
    chooseConversation(host, approved, workspaceA);
    waitForDraft(host, approved, true);
    host.setEnabled(agentModule, false);
    waitForDraft(host, approved, false);
    auto* mode = control<QComboBox>(host, "loomAiMode");
    until([&] { return !mode->isEnabled() && mode->currentIndex() == 0; },
          "removing plan review authority did not restore direct Q&A mode");
    host.setEnabled(agentModule, true);
    const auto recovered = waitForDraft(host, approved, true);
    const QPointer<QPushButton> staleApproval = recovered->findChild<QPushButton*>("loomAiApprovePlanReview");

    chooseConversation(host, rejected, workspaceB);
    auto* rejecting = waitForDraft(host, rejected, true);
    lateClick(staleApproval);
    verify(checklist(host).isEmpty() && available(rejecting, "loomAiRejectPlanReview"),
           "a stale approval affected the different workspace's pending draft");
    const QPointer<QPushButton> rejectButton = rejecting->findChild<QPushButton*>("loomAiRejectPlanReview");
    rejectButton->click();
    until([&] { return isFinal(visibleReview(host, rejected)); }, "the rejected draft did not reach a final state");
    verify(checklist(host).isEmpty(), "rejecting a draft published a checklist");

    chooseConversation(host, approved, workspaceA);
    const QPointer<QPushButton> approveButton = waitForDraft(host, approved, true)->findChild<QPushButton*>("loomAiApprovePlanReview");
    approveButton->click();
    if (approveButton) QMetaObject::invokeMethod(approveButton, "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    until([&] { return checklist(host) == approved.steps; }, "cold approval did not publish exactly the frozen checklist");
    host.capture(evidence.filePath("reviewed-plan-approved.png"));

    chooseConversation(host, moved, workspaceA);
    const QPointer<QPushButton> movedApproval = waitForDraft(host, moved, true)->findChild<QPushButton*>("loomAiApprovePlanReview");
    verify(QMetaObject::invokeMethod(host.chat(), "moveSessionRequested", Qt::DirectConnection,
                                    Q_ARG(QString, moved.conversation), Q_ARG(QString, workspaceB)),
           "could not move the pending conversation to another workspace");
    chooseConversation(host, moved, workspaceB);
    until([&] {
        return !available(visibleReview(host, moved), "loomAiApprovePlanReview") && (!movedApproval || !movedApproval->isVisible());
    }, "moving the conversation did not revoke the old review");
    lateClick(movedApproval);
    verify(checklist(host).isEmpty(), "an expired draft produced a checklist after its workspace changed");
}

void reopen(InstalledHost& host)
{
    chooseConversation(host, approved, workspaceA);
    until([&] { return checklist(host) == approved.steps; }, "cold reload changed the approved checklist");
    verify(!available(visibleReview(host, approved), "loomAiApprovePlanReview"), "a final approval could be repeated after cold reload");
    chooseConversation(host, rejected, workspaceB);
    until([&] { return isFinal(visibleReview(host, rejected)); }, "cold reload did not recover the rejected draft");
    verify(checklist(host).isEmpty(), "a rejected checklist appeared after cold reload");
    chooseConversation(host, moved, workspaceB);
    verify(!available(visibleReview(host, moved), "loomAiApprovePlanReview"), "the wrong workspace regained review authority");
}
}

void exerciseInstalledPlanReview(InstalledHost& host, const QString& phase, const QString& evidence)
{
    if (phase == "plan-review-draft") {
        draftPlan(host, approved);
        host.capture(QDir(evidence).filePath("reviewed-plan-pending.png"));
        draftPlan(host, rejected);
        draftPlan(host, moved);
    } else if (phase == "plan-review-decide") {
        decidePlans(host, QDir(evidence));
    } else {
        verify(phase == "plan-review-reopen", "unexpected installed plan review phase");
        reopen(host);
    }
}
