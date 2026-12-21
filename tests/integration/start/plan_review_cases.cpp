#include "plan_review_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/plan_review_session.hpp>
#include <loom_ai/session.hpp>
#include <QAbstractButton>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <iostream>

namespace {
using namespace loom_ai::ports;
using State = PlanReviewState;
using Choice = PlanReviewChoice;

const QString rejectPrompt = "请用两个简短步骤规划一次纸飞机试飞。";
const QString approvePrompt = "请用两个简短步骤规划一次读书会。";

class ReviewCases {
public:
    explicit ReviewCases(InstalledHost& app)
        : host(app), sessions(host.service<SessionPort>({sessionKey})),
          reviews(host.service<PlanReviewSessionPort>({planReviewSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& port) {
            listener = port.subscribe([this](const auto& next) { state = next; });
        }));
        until([&] { return listener && state.agentAvailable && review().available; },
              "plan review requires active Session, Agent and Harness");
    }

    void prepare(const QString& model, unsigned short port)
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port));
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "cannot save plan model");
        command({SessionAction::CreateWorkspace, {}, "Plan approval"});
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty(), "missing review workspace");
        generate(rejectPrompt);
        command({SessionAction::Select, {}, workspace});
        generate(approvePrompt);
        host.capture("start-plan-draft.png");
        std::cout << "Saved two pending drafts without publishing checklists.\n" << std::flush;
    }

    void reopen(bool decide)
    {
        const auto sessions = state.sessions;
        verify(sessions.size() == 2, "expected both plan sessions after restart");
        for (const auto& session : sessions) {
            command({SessionAction::Select, session.id, {}});
            verify(state.turns.size() == 1 && !state.busy, "plan replay started another run");
            const auto& prompt = state.turns.first().prompt;
            const bool approve = prompt == approvePrompt;
            verify(approve || prompt == rejectPrompt, "unexpected plan session");
            const auto draft = validated();
            if (decide) {
                pending(draft);
                click(approve ? "LoomAiApprovePlanReview" : "LoomAiRejectPlanReview");
                until([&] {
                    checkUi();
                    const auto result = review();
                    return !result.busy && result.state == (approve ? State::Approved : State::Rejected);
                }, "plan decision did not settle");
            }
            const auto result = validated();
            verify(!result.mayDecide && result.digest == draft.digest &&
                   result.state == (approve ? State::Approved : State::Rejected) &&
                   result.choice == (approve ? Choice::Approve : Choice::Reject) &&
                   !visible<QAbstractButton>("LoomAiApprovePlanReview") && !visible<QAbstractButton>("LoomAiRejectPlanReview") &&
                   !visible<QAbstractButton>("LoomAiContinuePlanReview"), "resolved review is still actionable");
            if (approve) {
                checklist(result, !decide);
                if (decide) {
                    click("LoomAiPlanStep");
                    until([&] {
                        checkUi();
                        return state.turns.first().events.first().checked && control<QCheckBox>("LoomAiPlanStep")->isChecked();
                    }, "approved step was not persisted");
                    checklist(validated(), true);
                }
                host.capture(decide ? "start-plan-approved.png" : "start-plan-progress.png");
            } else {
                verify(status() == "计划已拒绝" && state.turns.first().events.isEmpty() &&
                       state.turns.first().answer.isEmpty() && !visible<QCheckBox>("LoomAiPlanStep"),
                       "declined review published a checklist");
                if (decide) host.capture("start-plan-rejected.png");
            }
        }
        std::cout << (decide ? "Rejected one draft, approved the other and checked its first step.\n"
                             : "Reopened both decisions and recovered the saved step progress.\n") << std::flush;
    }

private:
    void command(SessionCommand request)
    {
        settled(sessions.invoke([request](SessionPort& port) { return port.command(request); }));
    }

    PlanReviewSnapshot review() const
    {
        PlanReviewSnapshot result;
        checked(reviews.withService([&](PlanReviewSessionPort& port) { result = port.planReview(); }));
        return result;
    }

    PlanReviewSnapshot validated() const
    {
        const auto result = review();
        verify(result.available && result.draft && !result.busy && !state.busy && state.turns.size() == 1 &&
               !result.digest.isEmpty() && result.digest == planReviewDigest(*result.draft),
               "missing plan draft or invalid review digest");
        const auto& scope = result.draft->scope;
        const auto& turn = state.turns.first();
        verify(turn.agent && !turn.running && turn.presetId == "plan-review" && turn.error.isEmpty() &&
               turn.runId == scope.runId && scope.conversationId == state.selectedId &&
               scope.workspaceId == state.selectedWorkspaceId && turn.pendingActionId.isEmpty(),
               "draft belongs to another turn or started an action");
        return result;
    }

    template<class T>
    T* visible(const char* name) const
    {
        for (auto* item : host.chat()->findChildren<T*>(QString::fromLatin1(name)))
            if (item->isVisible()) return item;
        return nullptr;
    }

    void checkUi() const
    {
        if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
            throw std::runtime_error(error->text().toStdString());
    }

    template<class T>
    T* control(const char* name) const
    {
        T* item = nullptr;
        until([&] { checkUi(); item = visible<T>(name); return item && item->isEnabled(); }, name);
        return item;
    }

    QString status() const { return control<QLabel>("LoomAiPlanReviewStatus")->text(); }
    void click(const char* name) const { control<QAbstractButton>(name)->click(); }

    void generate(const QString& prompt)
    {
        auto* input = control<QPlainTextEdit>("LoomAiComposer");
        input->setPlainText("/plan-review");
        click("LoomAiSend");
        input->setPlainText(prompt);
        click("LoomAiSend");
        until([&] {
            checkUi();
            if (state.turns.isEmpty() || state.busy) return false;
            if (!state.turns.first().error.isEmpty()) throw std::runtime_error(state.turns.first().error.toStdString());
            return review().mayDecide;
        }, "local model did not produce a reviewable plan", 85000);
        pending(validated());
    }

    void pending(const PlanReviewSnapshot& value) const
    {
        verify(value.state == State::Pending && value.choice == Choice::Unspecified && value.mayDecide &&
               status() == "等待审核" && !visible<QCheckBox>("LoomAiPlanStep") &&
               state.turns.first().answer.isEmpty() && state.turns.first().events.isEmpty(),
               "pending draft was automatically decided or published");
        QStringList lines;
        for (const auto& step : value.draft->plan.steps)
            lines.append(QString::number(lines.size() + 1) + ". " + step.text);
        auto* text = control<QPlainTextEdit>("LoomAiPlanReviewSteps");
        verify(text->isReadOnly() && text->toPlainText() == lines.join('\n'), "draft card differs from the saved plan");
        control<QAbstractButton>("LoomAiApprovePlanReview");
        control<QAbstractButton>("LoomAiRejectPlanReview");
    }

    void checklist(const PlanReviewSnapshot& value, bool checkedFirst) const
    {
        const auto& steps = value.draft->plan.steps;
        const auto& events = state.turns.first().events;
        QList<QCheckBox*> boxes;
        for (auto* box : host.chat()->findChildren<QCheckBox*>("LoomAiPlanStep"))
            if (box->isVisible()) boxes.append(box);
        verify(status() == "计划已批准" && !visible<QPlainTextEdit>("LoomAiPlanReviewSteps") &&
               !steps.isEmpty() && boxes.size() == steps.size() && events.size() == steps.size(),
               "approved review did not produce one checklist");
        for (int i = 0; i < steps.size(); ++i) {
            const bool expected = checkedFirst && i == 0;
            verify(events[i].kind == "plan_step" && events[i].text == steps[i].text && events[i].checked == expected &&
                   boxes[i]->accessibleName() == steps[i].text && boxes[i]->isChecked() == expected &&
                   boxes[i]->property("stepId").toString() == events[i].id, "saved plan and tracked progress disagree");
        }
    }

    InstalledHost& host;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<PlanReviewSessionPort> reviews;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exercisePlanReview(InstalledHost& host, const QDir& packages, const QDir& workspace,
                        const QString& model, unsigned short port, const QString& stage)
{
    verify(port && !model.isEmpty(), "missing plan audit endpoint or model");
    if (stage == "--plan-drafts") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
    }
    for (const auto* id : {"llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials"})
        host.installed(QString("org.loom.ai.") + id);
    host.showChat();
    ReviewCases test(host);
    if (stage == "--plan-drafts") test.prepare(model, port);
    else test.reopen(stage == "--review-plans");
}
