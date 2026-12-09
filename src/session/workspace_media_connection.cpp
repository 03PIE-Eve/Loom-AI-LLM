#include "workspace_media_connection.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;
namespace ui = loom::ai::ui;

WorkspaceMediaConnection::WorkspaceMediaConnection(std::function<void()> changed)
    : changed_(std::move(changed)), scheduler_(std::make_shared<pr::qt::QtScheduler>(this)) {}
bool WorkspaceMediaConnection::available() const { return ref_ && !lifetime_.isCancellationRequested(); }
void WorkspaceMediaConnection::cancel()
{
    stop_.requestCancel();
    stop_ = pr::CancellationSource{};
}
void WorkspaceMediaConnection::attach(pr::ServiceRef<ports::WorkspaceMediaPort> ref, pr::CancellationToken lifetime)
{
    detach();
    ref_ = std::move(ref);
    lifetime_ = lifetime;
    changed_();
}
void WorkspaceMediaConnection::detach() { cancel(); ref_.reset(); changed_(); }
void WorkspaceMediaConnection::bind(ui::WorkspaceBrowser* panel)
{
    if (panel_) disconnect(panel_->mediaPane(), nullptr, this, nullptr);
    cancel();
    panel_ = panel;
    auto* pane = panel->mediaPane();
    connect(pane, &QObject::destroyed, this, [this] { cancel(); });
    connect(pane, &ui::WorkspaceMediaPane::invalidated, this, [this] { cancel(); });
    connect(pane, &ui::WorkspaceMediaPane::requested, this,
        [this, view = QPointer<ui::WorkspaceMediaPane>(pane)](QString request, QString relative, int page, QByteArray digest) {
            if (!panel_ || !view || !panel_->isVisible()) return;
            const auto root = panel_->root();
            if (!available() || root.identity.isEmpty()) {
                view->deliver(request, {}, tr("媒体预览服务不可用")); return;
            }
            cancel();
            const auto token = stop_.token();
            const auto lifetime = lifetime_;
            auto result = std::make_shared<ports::WorkspaceMediaPreview>();
            ++pending_;
            ref_->invoke([root, relative, page, digest, token, result](auto& port) {
                return port.render(root, relative, page, digest, token, result);
            }).thenOn(scheduler_, [this, view, request, token, lifetime, result](const pr::Result<void>& outcome) {
                --pending_;
                if (view && !token.isCancellationRequested() && !lifetime.isCancellationRequested())
                    view->deliver(request, *result, outcome.hasValue() ? QString{} : QString::fromStdString(outcome.error().message));
            });
        });
}
}
