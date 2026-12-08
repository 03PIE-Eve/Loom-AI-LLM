#include "workspace_search_connection.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;
using loom::ai::ui::WorkspaceSearchPane;

WorkspaceSearchConnection::WorkspaceSearchConnection(std::function<void()> changed)
    : changed_(std::move(changed)), scheduler_(std::make_shared<pr::qt::QtScheduler>(this)) {}

bool WorkspaceSearchConnection::available() const { return ref_ && !lifetime_.isCancellationRequested(); }

void WorkspaceSearchConnection::cancel()
{
    stop_.requestCancel();
    stop_ = pr::CancellationSource{};
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceSearchPort> ref, pr::CancellationToken lifetime)
{
    detach();
    ref_ = std::move(ref);
    lifetime_ = lifetime;
    changed_();
}

void WorkspaceSearchConnection::detach()
{
    cancel();
    ref_.reset();
    changed_();
}

void WorkspaceSearchConnection::bind(loom::ai::ui::WorkspaceBrowser* panel)
{
    if (panel_) {
        disconnect(panel_, nullptr, this, nullptr);
        disconnect(panel_->searchPane(), nullptr, this, nullptr);
    }
    cancel();
    panel_ = panel;
    auto* pane = panel->searchPane();
    connect(panel, &QObject::destroyed, this, [this] { cancel(); });
    connect(pane, &WorkspaceSearchPane::invalidated, this, [this] { cancel(); });
    connect(pane, &WorkspaceSearchPane::requested, this, [this](const QString& request, const QString& directory, const QString& query) {
        if (!panel_ || !panel_->isVisible()) return;
        auto pane = QPointer<WorkspaceSearchPane>(panel_->searchPane());
        const auto root = panel_->root();
        if (!available() || root.identity.isEmpty()) { pane->deliver(request, {}, tr("查找服务不可用")); return; }
        const auto token = stop_.token();
        const auto lifetime = lifetime_;
        auto output = std::make_shared<ports::WorkspaceMatches>();
        ++pending_;
        ref_->invoke([root, directory, query, token, output](ports::WorkspaceSearchPort& port) {
            return port.search(root, directory, query, token, output);
        }).thenOn(scheduler_, [this, pane, request, token, lifetime, output](const pr::Result<void>& result) {
            --pending_;
            if (pane && !token.isCancellationRequested() && !lifetime.isCancellationRequested())
                pane->deliver(request, *output, result.hasValue() ? QString{} : QString::fromStdString(result.error().message));
        });
    });
}
}
