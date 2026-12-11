#pragma once

#include "history_lane.hpp"
#include "workbench_view.hpp"
#include <loom_ai/scheduled_workflow.hpp>
#include <loom_ai/scheduled_workflow_calendar.hpp>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>

namespace loom_ai {

class SessionController;

class ScheduledWorkflowConnection final : public QObject {
public:
    explicit ScheduledWorkflowConnection(SessionController& owner);
    void attach(plugin_runtime::ServiceRef<ports::ScheduledWorkflowPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::ScheduledWorkflowCalendarPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::HarnessPort>, plugin_runtime::CancellationToken);
    void detach();
    void detachCalendar();
    void detachTools();
    void bind(loom::ai::ui::WorkbenchView&);
    void setScope(QString scope, QString recurringScope);
    struct TemplateCallbacks {
        std::function<bool(const QString& templateId)> available;
        std::function<bool(HistoryWorkflow)> dispatch;
        std::function<void(const ports::WorkflowRunIdentity&)> revoke;
        std::function<void(const QVector<HistoryTemplateSchedule>&)> changed;
    };
    void setTemplateScopes(QString once, QString recurring);
    void setTemplateCallbacks(TemplateCallbacks);
    QString templateScope(bool recurring = false) const;
    bool templateAvailable(const QString& templateId, bool recurring = false) const;
    void saveTemplate(HistoryTemplateScheduleGrant);
    void cancelTemplate(const QString& conversation, const QString& workspace, const QString& id);
    void invalidateTemplateRoute();
    void render();
    void stop();
    bool busy() const { return operations_ != 0; }
    bool busyFor(const QString& conversation) const;
    bool available(bool recurring = false) const;
    HistoryScheduledRoute route() const;
    quint64 binding(bool recurring = false) const { return recurring ? calendarBinding_ : binding_; }
    bool bindingCurrent(bool recurring, quint64 generation) const
    { return generation == binding(recurring) && serviceAvailable(recurring); }

private:
    using View = loom::ai::ui::WorkbenchView;
    struct Staged {
        HistoryScheduledWorkflowAdmission launch;
        qint64 expiresAtUtcMs = 0;
        bool recurring = false;
        qint64 occurrenceAtUtcMs = 0;
    };
    void post(HistoryLane::Work, const QString& claimingConversation = {});
    void poll();
    void reconcile(const QVector<HistoryScheduledWorkflow>&);
    void reconcileCalendar(const QVector<HistoryRecurringWorkflow>&);
    void reconcileTemplates(const QVector<HistoryTemplateSchedule>&, const QVector<PendingTemplateScheduleDispatch>&);
    void resolveTemplate(const HistoryTemplateSchedule&, const TemplateScheduleEntry&);
    void acknowledgeTemplate(const HistoryTemplateSchedule&, const TemplateScheduleOccurrence&, quint64 generation,
                             bool alreadyAcknowledged, bool mayDispatch);
    void dispatchTemplate(const HistoryTemplateSchedule&, const TemplateScheduleOccurrence&, bool confirmAcknowledgement = false);
    void interruptTemplate(const HistoryWorkflow&);
    void notifyTemplateRevocation(const QVector<ports::WorkflowRunIdentity>&);
    void registerTemplate(const HistoryTemplateSchedule&, qint64 nowUtcMs);
    void cancelTemplateTiming(const TemplateScheduleDefinition&);
    void applyDue(const HistoryScheduledWorkflow&, const ports::ScheduledWorkflowEntry&);
    void applyRecurringDue(const HistoryRecurringWorkflow&, const ports::RecurringWorkflowEntry&);
    void acknowledge(const QString& id, const ports::ScheduledWorkflowDefinition&);
    void acknowledgeRecurring(const QString& id, qint64 occurrenceAtUtcMs);
    void dispatchAcknowledged(const QString& id);
    void abandon(const HistoryAdmission&);
    void abandonStaged(bool recurring);
    void show(const QString& conversation);
    void present(const QString& conversation, const QVector<HistoryScheduledWorkflow>&,
                 const QVector<HistoryRecurringWorkflow>&);
    void review(const QString& conversation, const loom::ai::ui::ScheduledWorkflowDraft&);
    void confirm(const QString& conversation, const QString& id);
    void cancel(const QString& conversation, const QString& id);
    bool serviceAvailable(bool recurring = false) const;
    bool templateTimingAvailable(bool recurring) const;
    bool templateProviderAvailable(const QString& templateId) const;
    bool materialAvailable() const;
    bool conversationBusy(const QString& conversation) const;

    SessionController& owner_;
    QPointer<View> view_;
    QTimer timer_;
    QString scope_, recurringScope_;
    QString templateOnceScope_, templateCalendarScope_;
    std::optional<plugin_runtime::ServiceRef<ports::ScheduledWorkflowPort>> service_;
    std::optional<plugin_runtime::ServiceRef<ports::ScheduledWorkflowCalendarPort>> calendar_;
    std::optional<plugin_runtime::ServiceRef<ports::HarnessPort>> tools_;
    plugin_runtime::CancellationToken lifetime_;
    plugin_runtime::CancellationToken calendarLifetime_;
    plugin_runtime::CancellationToken toolsLifetime_;
    std::optional<HistoryScheduledWorkflowGrant> review_;
    std::optional<HistoryRecurringWorkflowGrant> recurringReview_;
    QSet<QString> claimingConversations_;
    QHash<QString, Staged> staged_;
    QHash<QString, ports::RecurringWorkflowEntry> calendarEntries_;
    TemplateCallbacks templateCallbacks_;
    QSet<QString> cancellingTemplates_;
    int operations_ = 0;
    quint64 binding_ = 0;
    quint64 calendarBinding_ = 0;
    quint64 templateRouteRevision_ = 0;
};

} // namespace loom_ai
