#include "session_controller.hpp"

#include <QDateTime>
#include <QUuid>
#include <algorithm>

namespace loom_ai {
namespace ui = loom::ai::ui;
namespace {
QString scheduleStatus(HistoryTemplateScheduleState state)
{
    using State = HistoryTemplateScheduleState;
    switch (state) {
    case State::Arming: return QObject::tr("正在登记");
    case State::Armed: return QObject::tr("等待到期");
    case State::Cancelled: return QObject::tr("已撤销");
    case State::Expired: return QObject::tr("许可已过期");
    case State::Exhausted: return QObject::tr("已达执行次数上限");
    case State::RouteChanged: return QObject::tr("模型设置已变更");
    case State::ScopeChanged: return QObject::tr("会话归属已变更");
    case State::InvalidRule: return QObject::tr("预约时间无效");
    case State::Missed: return QObject::tr("已错过执行");
    }
    return {};
}
}

bool SessionController::workflowScheduleViewCurrent(const QString& conversation, const QString& workspace) const
{
    return page_ && open_ && historyReady_ && !stopping_ && !filter_.archived && !conversation.isEmpty() &&
        conversation == selected_ && workspace == selectedWorkspaceId_;
}

void SessionController::bindWorkflowSchedules(View* view)
{
    connect(view, &View::workflowScheduleRequested, this,
            [this, view](const QString& conversation, const QString& workspace, const ui::WorkflowScheduleDraft& draft) {
        if (page_ != view || !workflowScheduleViewCurrent(conversation, workspace)) return;
        const auto route = schedules_.route();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const bool recurring = draft.rule.has_value();
        const auto definitions = workflows_.templates();
        const bool validFields = !definitions.isEmpty() && definitions.front().id == draft.templateId &&
            definitions.front().fields.size() == draft.fields.size() &&
            std::equal(draft.fields.cbegin(), draft.fields.cend(), definitions.front().fields.cbegin(),
                [](const auto& field, const auto& definition) { return field.id == definition.id; }) &&
            !ports::workflowInputDigest(draft.templateId, draft.fields).isEmpty();
        const bool validTime = draft.expiresAtUtcMs > now && (recurring ? draft.maxRuns > 0 :
            draft.dueAtUtcMs > now && draft.dueAtUtcMs < draft.expiresAtUtcMs && draft.maxRuns == 1);
        if (!validFields || !validTime || draft.provider != route.provider || draft.model != route.model ||
            QUrl(draft.endpoint) != QUrl(route.endpoint) || !schedules_.templateAvailable(draft.templateId, recurring)) {
            showError(tr("预约条件已变化，请重新确认当前会话、模型和执行时间。"));
            return;
        }
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto scope = schedules_.templateScope(recurring);
        TemplateScheduleDefinition timing;
        if (recurring) timing = ports::RecurringWorkflowDefinition{id, scope, conversation, *draft.rule};
        else timing = ports::ScheduledWorkflowDefinition{id, scope, conversation, draft.dueAtUtcMs};
        schedules_.saveTemplate({std::move(timing), workspace, definitions.front().label, draft.templateId, draft.fields,
            route, draft.expiresAtUtcMs, draft.maxRuns});
    });
    connect(view, &View::workflowSchedulesRequested, this, [this, view](const QString& conversation, const QString& workspace) {
        if (page_ != view || !workflowScheduleViewCurrent(conversation, workspace)) return;
        const QPointer<View> requestPage(view);
        lane_.post([this, requestPage, conversation, workspace](HistoryLane::Storage& db) {
            auto rows = db->templateSchedules(conversation);
            return [this, requestPage, conversation, workspace, rows = std::move(rows)] {
                if (requestPage && page_ == requestPage && workflowScheduleViewCurrent(conversation, workspace))
                    renderWorkflowSchedules(rows);
            };
        }, [this, requestPage](const QString& error) { if (requestPage && page_ == requestPage) showError(error); });
    });
    connect(view, &View::workflowScheduleCancelRequested, this,
            [this, view](const QString& conversation, const QString& workspace, const QString& id) {
        if (page_ != view || !workflowScheduleViewCurrent(conversation, workspace) || id.isEmpty()) return;
        schedules_.cancelTemplate(conversation, workspace, id);
        workflows_.interruptSchedule(conversation, workspace, id);
    });
}

void SessionController::renderWorkflowSchedules(const QVector<HistoryTemplateSchedule>& source)
{
    if (!workflowScheduleViewCurrent(selected_, selectedWorkspaceId_)) return;
    using State = HistoryTemplateScheduleState;
    QVector<ui::WorkflowScheduleRow> rows;
    for (const auto& item : source) {
        if (item.workspaceId != selectedWorkspaceId_) continue;
        const auto& conversation = std::visit([](const auto& def) -> const QString& { return def.conversationId; }, item.definition);
        if (conversation != selected_) continue;
        const auto& id = std::visit([](const auto& def) -> const QString& { return def.id; }, item.definition);
        const auto* once = std::get_if<ports::ScheduledWorkflowDefinition>(&item.definition);
        const auto* repeating = std::get_if<ports::RecurringWorkflowDefinition>(&item.definition);
        const bool revocable = item.state == State::Arming || item.state == State::Armed ||
            (item.state == State::Exhausted && item.unsettledRun);
        rows.append({id, item.title, scheduleStatus(item.state), once ? once->dueAtUtcMs : 0,
            repeating ? std::optional{repeating->rule} : std::nullopt, item.maxAdmitted, item.admittedCount, revocable});
    }
    page_->showWorkflowSchedules(selected_, selectedWorkspaceId_, rows);
}
}
