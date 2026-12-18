/** @file p2_cases.cpp
 * @brief 从工作台实际安装目录核对 AI 插件的装载、退役与配套选择。
 */
#include "p2_cases.hpp"
#include "../installed_host.hpp"
#include <loom_ai/ports.hpp>
#include <loom_ai/material_source.hpp>
#include <loom_ai/compaction.hpp>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <iostream>

namespace {
using namespace loom_ai::ports;
namespace pr = plugin_runtime;

/** @brief 通过服务引用读取，等待该次调用的租约真实结算。 */
bool readOnce(const pr::ServiceRef<MaterialToolPort>& binding, Material material, pr::CancellationToken stop,
              const std::shared_ptr<ToolReply>& reply)
{
    auto task = binding.invoke([&](MaterialToolPort& port) { return port.read(material, stop, reply); });
    until([&] { return task.isReady(); }, "material read did not settle");
    return task.tryResult()->hasValue();
}
}

void exerciseMaterialGeneration(InstalledHost& host, const QDir& packages)
{
    const auto module = QStringLiteral("org.loom.ai.tool.materials");
    host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), module);
    const auto current = [&] {
        until([&] { return host.published<MaterialToolPort>(materialsKey); }, "missing material child");
        return host.service<MaterialToolPort>({materialsKey});
    };
    const auto description = [](const auto& binding) {
        QString id;
        checked(binding.withService([&](MaterialToolPort& port) { id = port.describe().generation; }));
        verify(!id.isEmpty(), "empty tool generation");
        return id;
    };
    Material material{"input", "example.md", "test", QCryptographicHash::hash("test", QCryptographicHash::Sha256).toHex()};
    const auto first = current();
    const auto previous = description(first);
    auto reply = std::make_shared<ToolReply>();
    auto invalid = material;
    invalid.bytes.append('!');
    verify(!readOnce(first, invalid, {}, reply) && reply->text.isEmpty(), "corrupt snapshot was read");
    pr::CancellationSource cancelled;
    cancelled.requestCancel();
    verify(!readOnce(first, material, cancelled.token(), reply) && reply->references.isEmpty(), "cancelled read succeeded");
    host.setEnabled(module, false);
    until([&] { return !host.published<MaterialToolPort>(materialsKey); }, "tool survived disable");
    host.setEnabled(module, true);
    const auto second = current();
    const auto next = description(second);
    verify(next != previous && !readOnce(first, material, {}, reply), "retired tool was reused");
    verify(readOnce(second, material, {}, reply) && reply->text == "test" && reply->references == QStringList{"input"},
           "replacement could not read authorized material");
    if (packages.exists("loom_ai_harness.pluginpkg"))
        host.exerciseMaterialApproval(packages, material);
    std::cout << "Materials pid=" << QCoreApplication::applicationPid() << " generations="
              << previous.toStdString() << "," << next.toStdString() << '\n';
}

namespace {
/** @brief 记录测试材料所有者实际核销次数，审批权与读取工具互相独立。 */
class Owner final : public MaterialSourcePort {
public:
    Material original;
    QString pending;
    QString grant;
    int reads = 0;

    pr::Result<QString> prepare(const QString& run, const QString& id, const Material& value) override
    {
        verify(run == "test" && pending.isEmpty() && value.id == original.id && value.bytes.isEmpty() &&
            original.sha256 == value.sha256, "material scope changed");
        pending = id;
        return pr::Result<QString>::success("ticket-" + id);
    }

    pr::Result<Material> checkout(const QString& run, const QString& id, const QString& ticket) override
    {
        verify(run == "test" && id == pending && grant == id && ticket == "ticket-" + id, "unexpected checkout");
        pending.clear();
        grant.clear();
        ++reads;
        return pr::Result<Material>::success(original);
    }

    void discard(const QString&, const QString& id, const QString&) override
    {
        if (pending == id) pending.clear();
    }
};
}

void InstalledHost::exerciseMaterialApproval(const QDir& packages, const Material& material)
{
    auto owner = std::make_shared<Owner>();
    owner->original = material;
    const auto fixture = checked(kernel_->registerPlugin("test.material-owner", [owner](pr::Context context) {
        checked(context.provide<MaterialSourcePort>({materialSourceKey}, owner));
        return pr::completedTask();
    }, {}, {pr::ServiceOutput::of<MaterialSourcePort>({materialSourceKey})}));
    settled(checked(kernel_->mount(fixture)).ready());
    install(packages.filePath("loom_ai_harness.pluginpkg"), "org.loom.ai.harness");
    until([&] { return published<HarnessPort>(harnessKey); }, "Harness not published");
    const auto harness = service<HarnessPort>({harnessKey});
    const auto generation = [&] {
        QVector<ToolDescription> tools;
        until([&] {
            checked(harness.withService([&](HarnessPort& port) { tools = port.tools(); }));
            return tools.size() == 1 && tools.first().name == "read_material";
        }, "no material binding");
        return tools.first().generation;
    };
    auto metadata = material;
    metadata.bytes.clear();
    RunInput run{"test", "read", {metadata.id}, {metadata}, {}};
    ToolAction action{run.runId, "old", "read_material", generation(), {{"materialId", metadata.id}}};
    auto output = std::make_shared<ToolReply>();
    const auto start = [&] {
        return harness.invoke([&](HarnessPort& port) {
            return port.execute(run, action, [](const PublicUpdate&) {}, output);
        });
    };
    const auto accept = [&] {
        bool allowed = false;
        checked(harness.withService([&](HarnessPort& port) { allowed = port.answer(run.runId, action.actionId, true); }));
        return allowed;
    };
    auto first = start();
    until([&] { return owner->pending == "old"; }, "no approval pending");
    disableEntry("loom.ai.tool.materials");
    until([&] { return first.isReady(); }, "approval not retired");
    verify(owner->pending.isEmpty(), "owner retained the retired approval ticket");
    verify(!first.tryResult()->hasValue() && !accept() && !owner->reads, "stale grant was used");
    setEnabled("org.loom.ai.tool.materials", true);
    const auto next = generation();
    verify(next != action.generation, "reused tool generation");
    action.actionId = "stale";
    auto stale = start();
    until([&] { return stale.isReady(); }, "stale action not refused");
    verify(!stale.tryResult()->hasValue() && owner->pending.isEmpty(), "old tool received new approval");
    action.generation = next;
    action.actionId = "current";
    auto approved = start();
    until([&] { return owner->pending == action.actionId; }, "missing new review");
    owner->grant = action.actionId;
    verify(accept(), "new grant refused");
    settled(approved);
    auto duplicate = start();
    until([&] { return duplicate.isReady(); }, "duplicate did not settle");
    verify(!duplicate.tryResult()->hasValue() && !accept() && owner->reads == 1 && output->text == "test",
           "read did not settle exactly once");
    std::cout << "Harness discarded retired approval, verified one fresh checkout." << std::endl;
}

void exerciseInvalidPackages(InstalledHost& host, const QDir& packages)
{
    const auto path = [&](const QString& sample) {
        const auto file = packages.filePath(sample + "/loom_ai_llm.pluginpkg");
        verify(QFileInfo::exists(file), "missing negative package fixture");
        return file;
    };
    const auto control = settled(host.previewPackage(path("control")));
    verify(control.item.id == "org.loom.ai.llm" && control.companions.size() == 3, "invalid positive control");
    for (const QString& sample : {"contract8", "missing", "range", "source"}) {
        const auto review = host.previewPackage(path(sample));
        until([&] { return review.isReady(); }, "negative package review did not settle");
        const auto result = review.tryResult();
        if (result->hasValue()) throw std::runtime_error("unexpected package approval " + sample.toStdString());
        std::cout << "Rejected " << sample.toStdString() << " (" << result->error().message << ")\n";
    }
    for (auto id : {"org.loom.ai.llm", "org.loom.ai.session", "org.loom.ai.ui", "org.loom.ai.compaction"})
        verify(!host.hasExtension(id), "failed preview wrote an extension");
}

void installChat(InstalledHost& host, const QDir& packages, bool minimal)
{
    auto review = settled(host.previewPackage(packages.filePath("loom_ai_llm.pluginpkg")));
    const auto compaction = QStringLiteral("org.loom.ai.compaction");
    verify(review.item.id == "org.loom.ai.llm" && review.companions.size() == 3, "unexpected companion set");
    for (auto& item : review.companions) {
        verify(item.selected && item.optional == (item.item.id == compaction), "wrong companion requirement");
        if (minimal && item.optional) item.selected = false;
    }
    settled(host.installReviewed(review));
    for (auto id : {"org.loom.ai.ui", "org.loom.ai.session", "org.loom.ai.llm"})
        verify(host.installed(id).instances == 1, "missing required chat instance");
    verify(host.hasExtension(compaction) == !minimal, "optional selection was ignored");
    host.showChat();
    if (!minimal) host.setEnabled(compaction, false);
    host.showChat();
    verify(!host.published<CompactionPort>(compactionKey), "unrequested compaction still active");
    std::cout << "Chat pid=" << QCoreApplication::applicationPid() << " compaction="
              << (minimal ? "never-installed" : "disabled") << '\n';
}
