#pragma once

#include "history_lane.hpp"
#include "workbench_view.hpp"
#include <loom_ai/scheduled_workflow.hpp>
#include <QHash>
#include <QPointer>
#include <QTimer>

namespace loom_ai {

class SessionController;

class ScheduledWorkflowConnection final : public QObject {
public:
    explicit ScheduledWorkflowConnection(SessionController& owner);
    void attach(plugin_runtime::ServiceRef<ports::ScheduledWorkflowPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::HarnessPort>, plugin_runtime::CancellationToken);
    void detach();
    void detachTools();
    void bind(loom::ai::ui::WorkbenchView&);
    void setScope(QString scope);
    void render();
    void stop();
    bool busy() const { return operations_ != 0; }
    bool busyFor(const QString& conversation) const;
    bool available() const;
    HistoryScheduledRoute route() const;
    quint64 binding() const { return binding_; }

private:
    using View = loom::ai::ui::WorkbenchView;
    struct Staged {
        HistoryScheduledWorkflowAdmission launch;
        qint64 expiresAtUtcMs = 0;
    };
    void post(HistoryLane::Work);
    void poll();
    void reconcile(const QVector<HistoryScheduledWorkflow>&);
    void applyDue(const HistoryScheduledWorkflow&, const ports::ScheduledWorkflowEntry&);
    void acknowledge(const QString& id, const ports::ScheduledWorkflowDefinition&);
    void dispatchAcknowledged(const QString& id);
    void abandon(const HistoryAdmission&);
    void show(const QString& conversation);
    void present(const QString& conversation, const QVector<HistoryScheduledWorkflow>&);
    void review(const QString& conversation, const loom::ai::ui::ScheduledWorkflowDraft&);
    void confirm(const QString& conversation, const QString& id);
    void cancel(const QString& conversation, const QString& id);
    bool serviceAvailable() const;
    bool materialAvailable() const;

    SessionController& owner_;
    QPointer<View> view_;
    QTimer timer_;
    QString scope_;
    std::optional<plugin_runtime::ServiceRef<ports::ScheduledWorkflowPort>> service_;
    std::optional<plugin_runtime::ServiceRef<ports::HarnessPort>> tools_;
    plugin_runtime::CancellationToken lifetime_;
    plugin_runtime::CancellationToken toolsLifetime_;
    std::optional<HistoryScheduledWorkflowGrant> review_;
    QHash<QString, Staged> staged_;
    int operations_ = 0;
    quint64 binding_ = 0;
};

} // namespace loom_ai
