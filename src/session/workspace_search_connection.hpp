#pragma once
#include "workspace_browser.hpp"
#include <loom_ai/workspace_read_tool.hpp>
#include <loom_ai/workspace_read_artifact.hpp>
#include <loom_ai/workspace_search_artifact.hpp>
#include <loom_ai/workspace_search_tool.hpp>
#include <plugin_runtime/qt/scheduler.hpp>
#include <QPointer>
#include <optional>

namespace loom_ai {
class ModelDispatch;
// Independent optional binding. It cannot enumerate files, accept materials or call the model.
class WorkspaceSearchConnection final : public QObject {
public:
    explicit WorkspaceSearchConnection(std::function<void()> changed);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceSearchPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceQueryPort>, plugin_runtime::CancellationToken);
    void detach();
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceReadToolPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceSearchArtifactPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceReadArtifactPort>, plugin_runtime::CancellationToken);
    void attach(plugin_runtime::ServiceRef<ports::WorkspaceSearchToolPort>, plugin_runtime::CancellationToken);
    void detachQuery();
    void detachRead();
    void detachArtifact();
    void detachReadArtifact();
    void detachTool();
    void bind(loom::ai::ui::WorkspaceBrowser* panel);
    bool available() const;
    bool queryAvailable() const;
    bool readAvailable() const;
    bool artifactAvailable() const;
    bool readArtifactAvailable() const;
    QString literalToolGeneration() const;
    plugin_runtime::CancellationToken toolLifetime() const { return tool_.lifetime; }
    std::optional<ports::WorkspaceSearchArtifact> openArtifact(const ports::WorkspaceSearchArtifactKey&) const;
    std::optional<QByteArray> openReadArtifact(ModelDispatch&, const ports::WorkspaceReadArtifactKey&) const;
    plugin_runtime::CancellationToken readArtifactLifetime() const { return readArtifact_.lifetime; }
    plugin_runtime::CancellationToken lifetime() const { return literal_.lifetime; }
    plugin_runtime::CancellationToken queryLifetime() const { return query_.lifetime; }
    plugin_runtime::CancellationToken readLifetime() const { return read_.lifetime; }
    bool busy() const { return pending_ != 0; }
private:
    template<class Port> struct Binding {
        std::optional<plugin_runtime::ServiceRef<Port>> ref;
        plugin_runtime::CancellationToken lifetime;
        plugin_runtime::CancellationSource stop;
        bool available() const { return ref && !lifetime.isCancellationRequested(); }
        void cancel() { stop.requestCancel(); stop = plugin_runtime::CancellationSource{}; }
    };
    template<class Port, class Query, class Output> void request(
        Binding<Port>& binding, const QString& id, const QString& directory, const Query& query,
        ports::Task (Port::*invoke)(ports::WorkspaceRoot, QString, Query, plugin_runtime::CancellationToken, std::shared_ptr<Output>),
        void (loom::ai::ui::WorkspaceSearchPane::*deliver)(const QString&, const Output&, const QString&));
    std::function<void()> changed_;
    QPointer<loom::ai::ui::WorkspaceBrowser> panel_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    Binding<ports::WorkspaceSearchPort> literal_;
    Binding<ports::WorkspaceQueryPort> query_;
    Binding<ports::WorkspaceReadToolPort> read_;
    Binding<ports::WorkspaceSearchArtifactPort> artifact_;
    Binding<ports::WorkspaceReadArtifactPort> readArtifact_;
    Binding<ports::WorkspaceSearchToolPort> tool_;
    int pending_ = 0;
};
}
