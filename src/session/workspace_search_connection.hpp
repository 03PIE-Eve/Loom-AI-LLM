#pragma once
#include "workspace_browser.hpp"
#include <plugin_runtime/qt/scheduler.hpp>
#include <QPointer>
#include <optional>

namespace loom_ai {
// Independent optional binding. It cannot enumerate files, accept materials or call the model.
class WorkspaceSearchConnection final : public QObject {
public:
    explicit WorkspaceSearchConnection(std::function<void()> changed);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceSearchPort>, plugin_runtime::CancellationToken);
    void detach();
    void bind(loom::ai::ui::WorkspaceBrowser* panel);
    bool available() const;
    plugin_runtime::CancellationToken lifetime() const { return lifetime_; }
    bool busy() const { return pending_ != 0; }
private:
    void cancel();
    std::function<void()> changed_;
    QPointer<loom::ai::ui::WorkspaceBrowser> panel_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::optional<plugin_runtime::ServiceRef<ports::WorkspaceSearchPort>> ref_;
    plugin_runtime::CancellationToken lifetime_;
    plugin_runtime::CancellationSource stop_;
    int pending_ = 0;
};
}
