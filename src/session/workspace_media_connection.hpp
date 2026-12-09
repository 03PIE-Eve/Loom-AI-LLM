#pragma once
#include "workspace_browser.hpp"
#include <plugin_runtime/qt/scheduler.hpp>
#include <QPointer>
#include <optional>

namespace loom_ai {
// The optional renderer owns a cancellable call for the active page.
class WorkspaceMediaConnection final : public QObject {
public:
    explicit WorkspaceMediaConnection(std::function<void()> changed);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceMediaPort>, plugin_runtime::CancellationToken);
    void detach();
    void bind(loom::ai::ui::WorkspaceBrowser* panel);
    bool available() const;
    bool busy() const { return pending_ != 0; }
private:
    void cancel();
    std::function<void()> changed_;
    QPointer<loom::ai::ui::WorkspaceBrowser> panel_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::optional<plugin_runtime::ServiceRef<ports::WorkspaceMediaPort>> ref_;
    plugin_runtime::CancellationToken lifetime_;
    plugin_runtime::CancellationSource stop_;
    int pending_ = 0;
};
}
