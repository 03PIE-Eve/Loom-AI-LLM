#pragma once

#include "history_lane.hpp"
#include "workbench_view.hpp"
#include <loom_ai/scheduled_workflow.hpp>
#include <loom_ai/scheduled_workflow_calendar.hpp>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QTimer>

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
    bool materialAvailable() const;
    bool conversationBusy(const QString& conversation) const;

    SessionController& owner_;
    QPointer<View> view_;
    QTimer timer_;
    QString scope_, recurringScope_;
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
    int operations_ = 0;
    quint64 binding_ = 0;
    quint64 calendarBinding_ = 0;
};

} // namespace loom_ai
