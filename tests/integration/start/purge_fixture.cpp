#include "../installed_host.hpp"
#include "purge_fixture.hpp"
#include "purge_inputs.hpp"
#include <plugin_runtime/extensions/qt_module.hpp>
#include <loom_ai/gateway.hpp>
#include <loom_ai/workspace_read_artifact.hpp>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <algorithm>

namespace pr = plugin_runtime;
namespace wb = pr::workbench;
namespace ai = loom_ai::ports;
using Package = pr::extensions::Package;
using Action = pr::ui::ExtensionAction;

namespace {
class MemoryModel final : public ai::ModelSettingsPort, public ai::GatewayPort {
public:
    ai::ModelRoute current() const override { return {"fixture", loopbackEndpoint(), false, false, 1}; }
    pr::Task<void> save(ai::ModelSettingsChange) override { throw std::runtime_error("model edits forbidden"); }
    pr::Task<QStringList> discover(QString, pr::CancellationToken) override { throw std::runtime_error("discovery forbidden"); }
    pr::Task<ai::TokenBudget> measure(ai::GatewayRequest request) override
    {
        verify(!purge::agentScenario.isEmpty() && request.route.model == current().model &&
               request.route.endpoint == current().endpoint && !request.image, "unexpected metering");
        pr::Promise<ai::TokenBudget> budget;
        budget.resolve(ai::TokenBudget{256, 32768});
        return budget.task();
    }
    pr::Task<ai::GatewayReply> generate(ai::GatewayRequest request, std::function<void(QString)> delta) override
    {
#if LOOM_AI_TEST_AGENT_PURGE
        if (!purge::agentScenario.isEmpty()) {
            verify(!request.messages.isEmpty() && request.route.model == current().model &&
                   request.route.endpoint == current().endpoint && !request.image && ++purge::agentCalls <= 12,
                   "unexpected Agent request");
            QString value = "synthetic result";
            if (request.output == ai::GatewayOutput::WorkflowStage) {
                const auto fields = QJsonDocument::fromJson(request.messages.last().text.toUtf8()).object();
                verify(purge::agentScenario == "workflow" && fields.contains("requirements"), "unknown stage");
                value = fields.contains("proposal") ?
                    R"({"coverage":[{"id":"R1","status":"covered","quote":"Login","reason":"Matches"}]})" :
                    R"({"requirements":[{"criterion":"Support login","quote":"login"}]})";
            } else {
                verify(request.output == ai::GatewayOutput::Text &&
                    (request.materials.isEmpty() || (purge::agentScenario == "material-workflow" &&
                     request.materials.size() == 1 && request.materials.first().text == "synthetic attachment")),
                    "unexpected Agent output or material");
            }
            if (delta) delta(value);
            pr::Promise<ai::GatewayReply> ready;
            ready.resolve(ai::GatewayReply{value, 12, 4});
            return ready.task();
        }
#endif
        verify(!request.messages.isEmpty() && request.messages.last().text == purge::question &&
               request.route.model == "fixture" && !request.image && request.materials.isEmpty() &&
               request.tools.isEmpty() && ++purge::calls == 1, "unexpected model input");
        delta(purge::answer);
        pr::Promise<ai::GatewayReply> ready;
        ready.resolve(ai::GatewayReply{purge::answer, 4, 4});
        return ready.task();
    }
};

bool permitted(const Package& package)
{
    const auto id = package.moduleId;
    const auto expected =
#if LOOM_AI_TEST_AGENT_PURGE
        id == purge::agent ? PURGE_agent :
#endif
        id == purge::ui ? PURGE_ui : id == purge::session ? PURGE_session :
                          id == purge::harness ? PURGE_harness : id == purge::files ? PURGE_tool_files : "";
    return *expected && package.pluginId == id.mid(4) && package.packageHash == expected &&
        purge::owned(package.manifestPath) && purge::owned(pr::extensions::Catalog::defaultRoot()) &&
        purge::owned(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)) &&
        QStandardPaths::isTestModeEnabled();
}

pr::Result<bool> supported(const Package& package)
{
    if (!permitted(package)) return pr::Result<bool>::success(false);
    const auto path = QFileInfo(package.manifestPath).canonicalFilePath();
    if (path.isEmpty()) return pr::Result<bool>::success(false);
    const auto records = pr::module::ModuleManager().snapshot();
    if (!records.hasValue()) return pr::Result<bool>::failure(records.error());
    for (const auto& row : records.value()) {
        if (row.role != pr::module::GenerationRole::Current || !row.descriptorAccepted ||
            row.manifest.moduleId != package.moduleId.toStdString() ||
            row.manifest.sha256 != package.sha256.toStdString() ||
            path.compare(QString::fromStdString(row.manifestPath), Qt::CaseInsensitive) != 0) continue;
        return pr::module::supportsQtPluginDataUninstall(row.generation, package.pluginId);
    }
    return pr::extensions::advertisesQtExtensionDataUninstall(package.manifestPath, package.moduleId,
                                                               package.pluginId, package.sha256);
}

pr::Result<void> eraseData(const Package& package, const QStringList& configurations)
{
    auto refuse = [] { return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::InvalidArgument,
                                                              "only isolated fixture data may be removed")); };
    if (!permitted(package) || package.moduleId == purge::files ||
        (package.moduleId == purge::harness && !LOOM_AI_TEST_HARNESS_PURGE)) return refuse();
    for (const auto& config : configurations) {
        if (config.trimmed().isEmpty()) continue;
        const auto doc = QJsonDocument::fromJson(config.toUtf8());
        if (!doc.isObject()) return refuse();
        const auto object = doc.object();
        for (const auto& key : object.keys()) {
            if ((key != "historyDir" && key != "journalDir" && key != "reminderDir" &&
                 key != "workflowDir" && key != "questionJournalDir") ||
                !purge::owned(object.value(key).toString())) return refuse();
        }
    }
    const auto loaded = pr::extensions::loadQtExtension(package.manifestPath, package.moduleId,
                                                       package.pluginId, package.sha256);
    if (!loaded.hasValue()) return pr::Result<void>::failure(loaded.error());
    return pr::module::deleteQtPluginLocalData(loaded.value().generation, package.pluginId, configurations);
}
}

void InstalledHost::mountPurgeFixtures(const QString& workspace)
{
    verify(purge::owned(workspace) && purge::owned(pr::extensions::Catalog::defaultRoot()),
           "the host would use a non-test workspace");
    const auto provider = checked(kernel_->registerPlugin("test.installed.purge.inputs", [](pr::Context context) {
        auto model = std::make_shared<MemoryModel>();
        checked(context.provide<ai::GatewayPort>(ai::gatewayKey, model));
        checked(context.provide<ai::ModelSettingsPort>({ai::modelSettingsKey}, model));
        auto data = std::make_shared<wb::WorkspacePluginDataUninstall>();
        data->canDeleteLocalData = supported;
        data->deleteLocalData = eraseData;
        checked(context.provide({wb::workspaceDataUninstallKey}, data));
        return pr::completedTask();
    }, {}, {pr::ServiceOutput::of<ai::GatewayPort>(ai::gatewayKey),
            pr::ServiceOutput::of<ai::ModelSettingsPort>({ai::modelSettingsKey}),
            pr::ServiceOutput::of<wb::WorkspacePluginDataUninstall>({wb::workspaceDataUninstallKey})}));
    settled(checked(kernel_->mount(provider)).ready());
}

void InstalledHost::purgeData(const QString& moduleId)
{
    const auto item = installed(moduleId);
    verify(std::find(item.actions.begin(), item.actions.end(), Action::UninstallAndDeleteData) != item.actions.end(),
           "installed module did not advertise manual data removal");
    settled(controls_->apply(Action::UninstallAndDeleteData, moduleId, {}, item.packageHash));
}

bool InstalledHost::rejectsPurge(const QString& moduleId, const QString& digest)
{
    const auto request = controls_->apply(Action::UninstallAndDeleteData, moduleId, {}, digest);
    until([&] { return request.isReady(); }, "rejected full removal did not settle");
    return !request.tryResult()->hasValue();
}

namespace {
// No Agent, model or existing session participates. A single synthetic file
// is approved by digest after the real Harness reports its approval request.
struct TestApproval final : ai::WorkspaceReadAuthorizationPort, ai::WorkspaceReadArtifactAuthorizationPort {
    ai::WorkspaceReadAction expected;
    ai::WorkspaceReadSelection selection;
    ai::WorkspaceReadArtifactKey key;
    bool approved = false, committed = false;
    pr::Result<ai::WorkspaceReadTicket> prepare(const ai::WorkspaceReadAction& action) override
    {
        verify(!approved && expected == action, "unexpected fixture action");
        return pr::Result<ai::WorkspaceReadTicket>::success({action.actionId, workspaceReadSelectionDigest(selection)});
    }
    pr::Result<ai::WorkspaceReadSelection> checkout(const ai::WorkspaceReadAction& action, const QString& id) override
    {
        verify(approved && expected == action && id == expected.actionId, "unexpected fixture checkout");
        return pr::Result<ai::WorkspaceReadSelection>::success(selection);
    }
    pr::Result<void> complete(const ai::WorkspaceReadReceipt& receipt, const QString& id, const ai::WorkspaceText& snapshot) override
    {
        verify(approved && receipt.action == expected && id == expected.actionId &&
               snapshot.sha256 == selection.expectedSha256, "unexpected fixture read");
        committed = true;
        return pr::Result<void>::success();
    }
    void discard(const ai::WorkspaceReadAction&, const QString&) override {}
    pr::Result<bool> retain(const ai::WorkspaceReadAction& action, const ai::WorkspaceReadTicket& ticket,
                             const ai::WorkspaceReadSelection& actual) override
    {
        return pr::Result<bool>::success(approved && expected == action && ticket.id == expected.actionId &&
            ticket.selectionSha256 == workspaceReadSelectionDigest(selection) &&
            ticket.selectionSha256 == workspaceReadSelectionDigest(actual));
    }
    pr::Result<void> publish(const ai::WorkspaceReadReceipt& receipt, const QString& id,
                             const ai::WorkspaceReadArtifactKey& artifact) override
    {
        verify(committed && receipt.action == expected && id == expected.actionId &&
               artifact.id == ai::workspaceReadArtifactId(id, artifact) && artifact.fileSha256 == selection.expectedSha256,
               "unexpected retained artifact");
        key = artifact;
        return pr::Result<void>::success();
    }
    pr::Result<void> authorizeOpen(const ai::WorkspaceReadArtifactKey& selected) override
    {
        verify(committed && !key.id.isEmpty() && selected.id == key.id, "invalid fixture preview");
        return pr::Result<void>::success();
    }
};
}

QStringList InstalledHost::createHarnessCopy(const QString& path, const QByteArray& bytes, const QString& journal)
{
    verify(purge::owned(path) && purge::owned(journal) && bytes.size() > 4096 &&
           !published<ai::WorkspaceReadAuthorizationPort>(ai::workspaceReadAuthorizationKey),
           "fixture approval must not replace a live service");
    auto root = std::make_shared<ai::WorkspaceRoot>();
    settled(service<ai::WorkspaceFilesPort>({ai::workspaceFilesKey}).invoke([&](auto& files) {
        return files.identify(QFileInfo(path).absolutePath(), {}, root);
    }));
    auto owner = std::make_shared<TestApproval>();
    const auto digest = [](const QByteArray& text) { return QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex(); };
    owner->selection = {{"workspace", *root, {}}, QFileInfo(path).fileName(), digest(bytes), 1};
    const auto provider = checked(kernel_->registerPlugin("test.installed.synthetic.approval", [owner](pr::Context context) {
        checked(context.provide<ai::WorkspaceReadAuthorizationPort>({ai::workspaceReadAuthorizationKey}, owner));
        checked(context.provide<ai::WorkspaceReadArtifactAuthorizationPort>({ai::workspaceReadArtifactAuthorizationKey}, owner));
        return pr::completedTask();
    }, {}, {pr::ServiceOutput::of<ai::WorkspaceReadAuthorizationPort>({ai::workspaceReadAuthorizationKey}),
            pr::ServiceOutput::of<ai::WorkspaceReadArtifactAuthorizationPort>({ai::workspaceReadArtifactAuthorizationKey})}));
    settled(checked(kernel_->mount(provider)).ready());
    until([&] { return published<ai::WorkspaceReadToolPort>(ai::workspaceReadToolKey); }, "Harness read tool not ready");
    auto tool = service<ai::WorkspaceReadToolPort>({ai::workspaceReadToolKey});
    auto& action = owner->expected;
    checked(tool.withService([&](auto& current) {
        action = {"test-read-run", "fixture-read", "wire-request", current.describe().generation, owner->selection.relativeFile};
    }));
    auto reply = std::make_shared<ai::ToolReply>();
    auto requested = std::make_shared<bool>(false);
    const auto pending = tool.invoke([&](auto& current) {
        return current.execute(action, {}, [requested](const ai::PublicUpdate& event) {
            if (event.kind == "approval_requested") *requested = true;
        }, reply);
    });
    until([&] { return *requested || pending.isReady(); }, "approval request timeout");
    verify(*requested && !pending.isReady() && !owner->committed, "read bypassed approval");
    owner->approved = true;
    checked(tool.withService([&](auto& current) {
        verify(current.answer(action.runId, action.actionId, true), "Harness rejected the approved read");
    }));
    settled(pending);
    verify(ai::validWorkspaceReadArtifactKey(owner->key) && !reply->text.isEmpty(), "read did not retain an artifact");
    checked(service<ai::WorkspaceReadArtifactPort>({ai::workspaceReadArtifactKey}).withService([&](auto& artifacts) {
        verify(checked(artifacts.open(owner->key)).utf8 == bytes, "the retained copy does not match its synthetic source");
    }));
    const auto receipt = digest(QJsonDocument(QJsonArray{action.runId, QString{}, "workspace-read"}).toJson(QJsonDocument::Compact));
    return {QDir(journal).filePath(QString::fromLatin1(receipt) + ".json"),
            QDir(journal).filePath("workspace-read-artifacts/" + QString::fromLatin1(owner->key.id) + ".json")};
}
