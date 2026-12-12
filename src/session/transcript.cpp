#include "transcript.hpp"
#include "workflow_template_connection.hpp"
#include "../skill_scope.hpp"

namespace loom_ai {
namespace ui = loom::ai::ui;
namespace {
QString activityTitle(const QString& kind, bool search)
{
    if (search) {
        static const QHash<QString, QString> searchTitles{
            {"approval_requested", QObject::tr("工作区检索申请")}, {"tool_completed", QObject::tr("工作区检索完成")},
            {"tool_denied", QObject::tr("已拒绝工作区检索")}, {"tool_cancelled", QObject::tr("工作区检索已取消")},
            {"tool_failed", QObject::tr("工作区检索失败")}, {"tool_unavailable", QObject::tr("工作区检索服务不可用")},
            {"decision_allowed", QObject::tr("用户允许本次检索")}, {"decision_denied", QObject::tr("用户拒绝本次检索")}
        };
        if (searchTitles.contains(kind)) return searchTitles.value(kind);
    }
    static const QHash<QString, QString> titles{
        {"approval_requested", QObject::tr("资料读取申请")}, {"tool_completed", QObject::tr("资料读取完成")},
        {"tool_denied", QObject::tr("已拒绝读取")}, {"tool_cancelled", QObject::tr("读取已取消")},
        {"tool_failed", QObject::tr("资料读取失败")}, {"tool_unavailable", QObject::tr("读取服务不可用")},
        {"decision_allowed", QObject::tr("用户允许本次读取")}, {"decision_denied", QObject::tr("用户拒绝本次读取")},
        {"delegation_started", QObject::tr("委派审阅已开始")}, {"delegation_completed", QObject::tr("委派审阅已完成")},
        {"skill_direct", QObject::tr("模型直接作答")}, {"skill_selected", QObject::tr("模型已选择技能")},
        {"skill_activated", QObject::tr("已激活技能")}, {"agent_preset", QObject::tr("本轮 Agent 预设")}, {"plan_step", QObject::tr("计划步骤")}
    };
    return titles.value(kind, kind);
}

QString workflowActivity(const QString& id)
{
    static const QHash<QString, QString> labels{
        {"workflow.read.started", QObject::tr("工作流 · 开始读取资料")},
        {"workflow.read.reused", QObject::tr("工作流 · 复用已获批的读取")},
        {"workflow.read.completed", QObject::tr("工作流 · 资料读取完成")},
        {"workflow.summary.started", QObject::tr("工作流 · 开始生成摘要")},
        {"workflow.summary.reused", QObject::tr("工作流 · 复用摘要")},
        {"workflow.summary.completed", QObject::tr("工作流 · 摘要完成")}
    };
    return labels.value(id);
}

QString presetLabel(const QString& value)
{
    // History from Contracts 1.1 stored the preset ID before labels were persisted.
    if (value == "analysis") return QObject::tr("只分析消息");
    if (value == "materials") return QObject::tr("读取所选资料");
    if (value == "plan-review") return QObject::tr("制定计划并审核");
    return value;
}
}

QVector<ui::Message> projectTranscript(const QVector<HistoryTurn>& turns, const QVector<HistoryEvent>& events,
                                      const QVector<HistoryDelegatedReview>& reviews,
                                      const QVector<HistoryTeamResultLink>& teamResults)
{
    QHash<QString, QVector<const HistoryEvent*>> byRun;
    for (const auto& event : events) byRun[event.runId].append(&event);
    QHash<QString, QString> childByRun;
    for (const auto& review : reviews) childByRun.insert(review.runId, review.childId);
    QHash<QString, QVector<ui::TeamResultLink>> teamByRun;
    for (const auto& child : teamResults) teamByRun[child.runId].append({child.childId, child.role});
    QVector<ui::Message> result;
    for (const auto& turn : turns) {
        if (turn.presetId == workflowTemplatePreset) {
            ui::Message workflow{ui::Message::Kind::Tool, turn.prompt};
            workflow.runId = turn.runId;
            result.append(std::move(workflow));
            if (turn.status == "completed" && !turn.text.isEmpty()) {
                ui::Message report{ui::Message::Kind::Assistant, turn.text};
                report.runId = turn.runId;
                report.deliverable = ui::DeliverableKind::WorkflowReport;
                result.append(std::move(report));
            }
            continue;
        }
        ui::Message prompt{ui::Message::Kind::User, turn.prompt};
        prompt.runId = turn.runId;
        if (turn.presetId == teamTextPreset && (turn.status == "running" || turn.status == "cancelling"))
            prompt.teamResults = teamByRun.value(turn.runId);
        if (turn.image) prompt.imageName = turn.image->name;
        QHash<QString, ui::Reference> materials;
        for (const auto& item : turn.materials) {
            const ui::Reference ref{item.name, QString::fromUtf8(item.content), item.materialId};
            prompt.references.append(ref);
            materials.insert(item.materialId, ref);
        }
        result.append(std::move(prompt));
        ui::Message answer{ui::Message::Kind::Assistant, turn.text};
        answer.runId = turn.runId;
        const bool completed = turn.status == "completed";
        QString workspaceReview;
        for (const auto* event : byRun.value(turn.runId)) {
            const auto& kind = event->kind;
            if (kind == "workspace_review_requested") {
                workspaceReview = QStringLiteral(R"({"state":"unavailable","files":[]})");
            } else if (kind == "workspace_review") {
                workspaceReview = event->text;
            } else if (kind == "workspace_search_result" && completed && usesWorkspaceSearch(turn.presetId)) {
                answer.workspaceSearch = event->text;
                answer.workspaceSearchRequiresLookup = ports::isWorkspaceSearchSkillPreset(turn.presetId);
            } else if (kind == "workspace_search_artifact" && completed && turn.presetId == loom_ai::ports::workspaceSearchPreset) {
                answer.hasWorkspaceSearchArtifact = true;
            } else if (kind == "goal_workspace_search_result" && completed && turn.mode == "goal") {
                answer.workspaceSearch = event->text;
                answer.workspaceSearchRequiresLookup = true;
            } else if (kind == "reference") {
                const auto it = materials.constFind(event->text);
                if (it != materials.cend()) answer.references.append(it.value());
            } else if (kind == "plan_step" && completed) {
                answer.planSteps.append({event->updateId, event->text, event->planStepChecked});
            } else if (kind == "progress") {
                const auto title = workflowActivity(event->updateId);
                if (!title.isEmpty()) result.append({ui::Message::Kind::Tool, title, event->text});
            } else if (kind == "delegation_started" || kind == "delegation_completed" || kind == "skill_activated" ||
                       kind == "skill_selected" || kind == "skill_direct" ||
                       kind == "agent_preset" || kind == "plan_step" || kind.startsWith("tool_") ||
                       kind.startsWith("approval_") || kind.startsWith("decision_")) {
                const auto detail = kind == "agent_preset" ? presetLabel(event->text) : event->text;
                result.append({ui::Message::Kind::Tool, activityTitle(kind, usesWorkspaceSearch(turn.presetId)), detail});
            }
        }
        if (completed) {
            if (turn.presetId == "plan-review" && turn.text.isEmpty()) continue;
            answer.hasWorkspaceReadArtifact = turn.hasWorkspaceReadArtifact;
            if (turn.mode == "agent" && !turn.runId.isEmpty() && !turn.text.trimmed().isEmpty()) {
                if (turn.presetId == "plan" || turn.presetId == "plan-review") answer.deliverable = ui::DeliverableKind::Plan;
                else if (turn.presetId == "material-workflow") answer.deliverable = ui::DeliverableKind::MaterialSummary;
                else if (turn.presetId == teamTextPreset) answer.deliverable = ui::DeliverableKind::WorkflowReport;
            }
            answer.workspaceReview = workspaceReview;
            answer.delegatedReviewChildId = childByRun.value(turn.runId);
            if (turn.presetId == teamTextPreset) answer.teamResults = teamByRun.value(turn.runId);
            result.append(std::move(answer));
        } else if (turn.status != "running" && turn.status != "cancelling" && turn.status != "awaiting_input") {
            const auto status = turn.status == "cancelled" ? QObject::tr("已停止") :
                                turn.status == "interrupted" ? QObject::tr("运行已中断") : QObject::tr("运行失败");
            const auto reason = turn.text.isEmpty() || turn.text == status ? status : status + "\n" + turn.text;
            const bool freshScope = turn.mode == "goal" || usesWorkspaceSearch(turn.presetId) ||
                turn.presetId == teamTextPreset;
            ui::Message end{ui::Message::Kind::System, reason, {}, {}, turn.runId, freshScope ? QString{} : turn.taskId};
            end.workspaceReview = workspaceReview;
            if (turn.presetId == teamTextPreset) end.teamResults = teamByRun.value(turn.runId);
            result.append(std::move(end));
        }
    }
    return result;
}
}
