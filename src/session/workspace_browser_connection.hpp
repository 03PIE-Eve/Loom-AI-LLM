#pragma once

#include "workbench_view.hpp"
#include <optional>

namespace loom_ai {

// The runtime's declared dependency keeps the supplier alive through detach().
class WorkspaceBrowserConnection {
public:
    using View = loom::ai::ui::WorkbenchView;
    using Port = ports::WorkspaceBrowserPort;
    void bind(View* view);
    void attach(plugin_runtime::ServiceRef<Port>, plugin_runtime::CancellationToken);
    void detach();
private:
    void mount();
    QPointer<View> view_;
    std::optional<plugin_runtime::ServiceRef<Port>> supplier_;
    plugin_runtime::CancellationToken lifetime_;
};

} // namespace loom_ai
