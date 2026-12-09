#include "workspace_browser_connection.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;

void WorkspaceBrowserConnection::bind(View* view)
{
    if (view_ && supplier_) view_->detachWorkspaceBrowser();
    view_ = view;
    mount();
}

void WorkspaceBrowserConnection::attach(pr::ServiceRef<Port> supplier, pr::CancellationToken lifetime)
{
    detach();
    supplier_ = std::move(supplier);
    lifetime_ = std::move(lifetime);
    mount();
}

void WorkspaceBrowserConnection::detach()
{
    if (!supplier_) return;
    if (view_) view_->detachWorkspaceBrowser();
    supplier_.reset();
}

void WorkspaceBrowserConnection::mount()
{
    if (!view_ || !supplier_ || lifetime_.isCancellationRequested()) return;
    const auto mounted = supplier_->withService([this](Port& source) {
        view_->attachWorkspaceBrowser(source, lifetime_);
    });
    if (!mounted.hasValue() && view_) view_->detachWorkspaceBrowser();
}

} // namespace loom_ai
