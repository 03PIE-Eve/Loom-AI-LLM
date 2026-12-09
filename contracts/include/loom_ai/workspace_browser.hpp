#pragma once

#include <loom_ai/workspace_query.hpp>
#include <functional>
#include <memory>
#include <variant>

class QWidget;

namespace loom_ai::ports {

inline constexpr char workspaceBrowserKey[] = "loom.ai.workspace-browser";

struct WorkspaceBrowserScope {
    QString workspaceId;
    WorkspaceRoot root;
    bool available = false;
    quint64 revision = 0;
};

using WorkspaceBrowserTarget = std::variant<WorkspaceMatch, WorkspacePathMatch, WorkspaceRegexMatch>;

struct WorkspaceBrowserCallbacks {
    std::function<void(quint64, QString)> rootRequested;
    std::function<void(quint64, QString)> directorySelected;
    std::function<void(quint64, QString, QByteArray)> attachmentSelected;
};

// The panel owns its detached QWidget. The host may temporarily reparent it.
// Creation, callbacks and destruction run on the UI thread. The panel must
// stop delivering callbacks and synchronously destroy its widget with itself.
// A callback carries the revision of the scope in which the action started.
class WorkspaceBrowserPanel {
public:
    virtual ~WorkspaceBrowserPanel() = default;
    virtual QWidget& widget() noexcept = 0;
    virtual void setScope(const WorkspaceBrowserScope&) = 0;
    virtual void open(const WorkspaceBrowserTarget&, const QString& literalQuery) = 0;
};

class WorkspaceBrowserPort {
public:
    virtual ~WorkspaceBrowserPort() = default;
    virtual std::unique_ptr<WorkspaceBrowserPanel> create(WorkspaceBrowserCallbacks) = 0;
};

} // namespace loom_ai::ports
