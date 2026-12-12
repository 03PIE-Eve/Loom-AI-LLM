#include "workspace_search_connection.hpp"
#include "model_dispatch.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;
using loom::ai::ui::WorkspaceSearchPane;

WorkspaceSearchConnection::WorkspaceSearchConnection(std::function<void()> changed)
    : changed_(std::move(changed)), scheduler_(std::make_shared<pr::qt::QtScheduler>(this)) {}

bool WorkspaceSearchConnection::available() const { return literal_.available(); }
bool WorkspaceSearchConnection::queryAvailable() const { return query_.available(); }
bool WorkspaceSearchConnection::readAvailable() const { return read_.available(); }
bool WorkspaceSearchConnection::artifactAvailable() const { return artifact_.available(); }
bool WorkspaceSearchConnection::readArtifactAvailable() const { return readArtifact_.available(); }

QString WorkspaceSearchConnection::literalToolGeneration() const
{
    if (!tool_.available()) return {};
    ports::ToolDescription description;
    const auto access = tool_.ref->withService([&](auto& port) { description = port.describe(); });
    return access.hasValue() && !tool_.lifetime.isCancellationRequested() && description.name == ports::workspaceSearchToolName &&
        description.function.value("name").toString() == description.name ? description.generation : QString{};
}

std::optional<QByteArray> WorkspaceSearchConnection::openReadArtifact(ModelDispatch& owner,
    const ports::WorkspaceReadArtifactKey& key) const
{
    if (!readArtifactAvailable()) return {};
    const auto ref = *readArtifact_.ref;
    const auto lifetime = readArtifact_.lifetime;
    auto result = owner.openWorkspaceReadArtifact(ref, key);
    return lifetime.isCancellationRequested() ? std::nullopt : std::move(result);
}

std::optional<ports::WorkspaceSearchArtifact> WorkspaceSearchConnection::openArtifact(
    const ports::WorkspaceSearchArtifactKey& key) const
{
    if (!artifactAvailable() || !ports::validWorkspaceSearchArtifactKey(key)) return {};
    const auto ref = *artifact_.ref;
    const auto lifetime = artifact_.lifetime;
    std::optional<pr::Result<ports::WorkspaceSearchArtifact>> opened;
    const auto access = ref.withService([&](ports::WorkspaceSearchArtifactPort& port) { opened.emplace(port.open(key)); });
    if (lifetime.isCancellationRequested() || !access.hasValue() || !opened || !opened->hasValue()) return {};
    const auto& result = opened->value();
    if (result.body.isEmpty() || result.body.size() > ports::maxWorkspaceSearchArtifactBytes ||
        ports::workspaceSearchArtifactDigest(result.body) != result.sha256) return {};
    return result;
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceSearchPort> ref, pr::CancellationToken lifetime)
{
    detach();
    literal_.ref = std::move(ref);
    literal_.lifetime = lifetime;
    changed_();
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceQueryPort> ref, pr::CancellationToken lifetime)
{
    detachQuery();
    query_.ref = std::move(ref);
    query_.lifetime = lifetime;
    changed_();
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceReadToolPort> ref, pr::CancellationToken lifetime)
{
    read_.ref = std::move(ref);
    read_.lifetime = lifetime;
    changed_();
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceSearchArtifactPort> ref, pr::CancellationToken lifetime)
{
    artifact_.ref = std::move(ref);
    artifact_.lifetime = lifetime;
    changed_();
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceReadArtifactPort> ref, pr::CancellationToken lifetime)
{
    readArtifact_.ref = std::move(ref);
    readArtifact_.lifetime = lifetime;
    changed_();
}

void WorkspaceSearchConnection::attach(pr::ServiceRef<ports::WorkspaceSearchToolPort> ref, pr::CancellationToken lifetime)
{
    tool_.ref = std::move(ref);
    tool_.lifetime = lifetime;
    changed_();
}

void WorkspaceSearchConnection::detach()
{
    literal_.cancel();
    literal_.ref.reset();
    changed_();
}

void WorkspaceSearchConnection::detachQuery()
{
    query_.cancel();
    query_.ref.reset();
    changed_();
}

void WorkspaceSearchConnection::detachRead()
{
    read_.ref.reset();
    changed_();
}

void WorkspaceSearchConnection::detachArtifact()
{
    artifact_.ref.reset();
    changed_();
}

void WorkspaceSearchConnection::detachReadArtifact()
{
    readArtifact_.ref.reset();
    changed_();
}

void WorkspaceSearchConnection::detachTool()
{
    tool_.ref.reset();
    changed_();
}

void WorkspaceSearchConnection::bind(loom::ai::ui::WorkspaceBrowser* panel)
{
    if (panel_) {
        disconnect(panel_, nullptr, this, nullptr);
        disconnect(panel_->searchPane(), nullptr, this, nullptr);
    }
    const auto cancel = [this] { literal_.cancel(); query_.cancel(); };
    cancel();
    panel_ = panel;
    auto* pane = panel->searchPane();
    connect(panel, &QObject::destroyed, this, cancel);
    connect(pane, &WorkspaceSearchPane::invalidated, this, cancel);
    connect(pane, &WorkspaceSearchPane::requested, this, [this](const QString& id, const QString& directory, const QString& query) {
        request(literal_, id, directory, query,
            &ports::WorkspaceSearchPort::search, &WorkspaceSearchPane::deliver);
    });
    connect(pane, &WorkspaceSearchPane::queryRequested, this,
        [this](const QString& id, const QString& directory, const ports::WorkspaceQuerySpec& query) {
        request(query_, id, directory, query,
            &ports::WorkspaceQueryPort::query, &WorkspaceSearchPane::deliverQuery);
    });
}

template<class Port, class Query, class Output>
void WorkspaceSearchConnection::request(Binding<Port>& binding, const QString& id, const QString& directory,
    const Query& query, ports::Task (Port::*invoke)(ports::WorkspaceRoot, QString, Query, pr::CancellationToken, std::shared_ptr<Output>),
    void (WorkspaceSearchPane::*deliver)(const QString&, const Output&, const QString&))
{
    if (!panel_ || !panel_->isVisible()) return;
    auto pane = QPointer<WorkspaceSearchPane>(panel_->searchPane());
    const auto root = panel_->root();
    if (!binding.available() || root.identity.isEmpty()) {
        (pane.data()->*deliver)(id, {}, tr("查找服务不可用"));
        return;
    }
    const auto token = binding.stop.token();
    const auto lifetime = binding.lifetime;
    auto output = std::make_shared<Output>();
    ++pending_;
    binding.ref->invoke([root, directory, query, token, output, invoke](Port& port) {
        return (port.*invoke)(root, directory, query, token, output);
    }).thenOn(scheduler_, [this, pane, id, token, lifetime, output, deliver](const pr::Result<void>& result) {
        --pending_;
        if (pane && !token.isCancellationRequested() && !lifetime.isCancellationRequested())
            (pane.data()->*deliver)(id, *output, result.hasValue() ? QString{} : QString::fromStdString(result.error().message));
    });
}
}
