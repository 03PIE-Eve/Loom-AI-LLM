#pragma once
#include "history_lane.hpp"
#include "model_dispatch.hpp"
#include "reminder_dialog.hpp"
#include "workbench_view.hpp"
#include <plugin_runtime/instance.hpp>
#include <QPointer>
#include <QTimer>
#include <optional>

namespace loom_ai {
class ReminderController final : public QObject {
public:
    using View = loom::ai::ui::WorkbenchView;
    using Notify = std::function<void(const QString&)>;
    explicit ReminderController(HistoryLane& lane);
    plugin_runtime::Result<void> mount(plugin_runtime::Context root);
    void attach(plugin_runtime::ServiceRef<ports::ReminderPort>, plugin_runtime::CancellationToken);
    void detach();
    void attachCalendar(plugin_runtime::ServiceRef<ports::ReminderCalendarPort>, plugin_runtime::CancellationToken);
    void detachCalendar();
    void attachManagement(plugin_runtime::ServiceRef<ports::ReminderManagementPort>, plugin_runtime::CancellationToken);
    void detachManagement();
    void attachProposal(plugin_runtime::ServiceRef<ports::ReminderProposalPort>, plugin_runtime::CancellationToken);
    void detachProposal();
    void setModel(std::shared_ptr<ModelDispatch> model) { model_ = std::move(model); }
    void setModelRoute(ModelConfig);
    void pollProposal();
    void setNotifier(Notify notify) { notify_ = std::move(notify); }
    void setScope(QString scope);
    void select(QString conversation, bool ready);
    void bind(View*);
    void stop();
    bool busy() const { return jobs_ != 0 || proposalJob_; }
private:
    struct ProposalJob {
        QString id, scope, conversation;
        QPointer<loom::ai::ui::ReminderDialog> dialog;
        quint64 epoch = 0;
        QVector<ports::ReminderCalendarEntry> rows;
        plugin_runtime::CancellationSource stop;
        std::optional<ports::Task> task;
    };
    bool available() const;
    bool calendarAvailable() const;
    bool managementAvailable() const;
    bool proposalAvailable() const;
    bool proposalCurrent(const ProposalJob&) const;
    void invalidateProposal();
    void beginProposal(const QString& input, const QDateTime& exactTime);
    void offerProposal(std::shared_ptr<ProposalJob>, const ports::ReminderProposal&);
    void applyProposal(const ProposalJob&, const ports::ReminderProposal&, const std::optional<ports::ReminderCalendarEntry>&);
    bool readRules(const QVector<ports::ReminderEntry>& entries);
    void refresh();
    void readInbox();
    void display();
    void error(QString key, const QString& text);
    void recover(const QString& key);
    void scheduleTimer();
    void invalidate();
    void poll();
    void deliver(const ports::ReminderEntry&);
    void openDialog();
    void closeDialog();
    void create(QString id, QString title, QString prompt, qint64 first, qint64 interval,
                std::optional<ports::ReminderCalendarRule> rule = {});
    void cancel(QString id);
    void finishCancel(const QString& id);
    void edit(ports::ReminderCalendarEntry expected, ports::ReminderEdit change);
    HistoryLane& lane_;
    QPointer<View> page_;
    QPointer<loom::ai::ui::ReminderDialog> dialog_;
    std::optional<plugin_runtime::ServiceRef<ports::ReminderPort>> ref_;
    plugin_runtime::CancellationToken lifetime_;
    std::optional<plugin_runtime::ServiceRef<ports::ReminderCalendarPort>> calendar_;
    plugin_runtime::CancellationToken calendarLifetime_;
    quint64 calendarEpoch_ = 0;
    QHash<QString, loom::ai::ui::CalendarLabel> rules_;
    QHash<QString, ports::ReminderCalendarEntry> editable_;
    std::optional<plugin_runtime::ServiceRef<ports::ReminderManagementPort>> management_;
    plugin_runtime::CancellationToken managementLifetime_;
    std::optional<plugin_runtime::ServiceRef<ports::ReminderProposalPort>> proposal_;
    plugin_runtime::CancellationToken proposalLifetime_;
    std::shared_ptr<ModelDispatch> model_;
    ModelConfig modelRoute_;
    quint64 proposalEpoch_ = 0;
    std::shared_ptr<ProposalJob> proposalJob_;
    QHash<QString, plugin_runtime::CancellationSource> deliveries_;
    QHash<QString, QString> cancelling_; // Reminder ID to the conversation which requested cancellation.
    Notify notify_;
    QTimer timer_;
    QString scope_, conversation_, errorKey_, lastError_;
    QVector<ports::ReminderEntry> entries_;
    QVector<HistoryReminder> inbox_;
    quint64 bindingEpoch_ = 0, inboxRevision_ = 0;
    int jobs_ = 0;
    bool ready_ = false, stopping_ = false;
};
}
