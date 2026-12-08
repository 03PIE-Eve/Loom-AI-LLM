#pragma once
#include "workspace_review_pane.hpp"
#include <plugin_runtime/qt/scheduler.hpp>
#include <QCache>
#include <QPointer>
#include <optional>

namespace loom_ai {

class WorkspaceReviewConnection final : public QObject {
public:
    using Scope = loom::ai::ui::WorkspaceReviewScope;
    using Report = ports::WorkspaceReviewReport;
    struct Capture {
        Scope scope;
        qint64 startedAt = 0, endedAt = 0;
        plugin_runtime::CancellationSource stop;
        std::shared_ptr<ports::WorkspaceReviewSnapshot> before;
    };
    using Job = std::shared_ptr<Capture>;
    explicit WorkspaceReviewConnection(std::function<void()> changed);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceReviewPort>, plugin_runtime::CancellationToken);
    void detach();
    bool available() const;
    Job request(const Scope&);
    void invalidate(const QString& workspace);
    void begin(Job, std::function<void()> ready);
    void end(Job, std::function<void(std::shared_ptr<Report>)> done);
    void remember(const QString& run, std::shared_ptr<const Report> report);
    std::shared_ptr<const Report> find(const QString& run) const;
    static QString metadata(const std::shared_ptr<Report>& report, qint64 startedAt = 0, qint64 endedAt = 0);
private:
    using Snapshot = ports::WorkspaceReviewSnapshot;
    using Invoke = std::function<ports::Task(ports::WorkspaceReviewPort&)>;
    void capture(Job, std::function<void(std::shared_ptr<Snapshot>)> done);
    void call(Job, Invoke, std::function<void(bool)> done);
    std::function<void()> changed_;
    std::optional<plugin_runtime::ServiceRef<ports::WorkspaceReviewPort>> ref_;
    plugin_runtime::CancellationToken lifetime_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    QVector<std::weak_ptr<Capture>> active_;
    QCache<QString, std::shared_ptr<const Report>> cache_;
};
}
