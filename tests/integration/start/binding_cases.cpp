/** @file binding_cases.cpp
 * @brief 在同一工作台上核对 Session 和 UI 的文件服务绑定及显式恢复。
 */
#include "../installed_host.hpp"
#include "p2_cases.hpp"
#include <loom_ai/session.hpp>
#include <loom_ai/workspace_browser.hpp>
#include <loom_ai/workspace_files.hpp>
#include <QPlainTextEdit>
#include <QPointer>
#include <algorithm>
#include <iostream>
#include <map>

namespace {
namespace pr = plugin_runtime;
using namespace loom_ai::ports;
using State = pr::InstanceState;

struct Links {
    std::map<pr::InstanceId, pr::Epoch> children;
    std::map<pr::InstanceId, pr::Epoch> parents;
    pr::InstanceId session{};
};

/** @brief 从声明边找出两个独立消费者，随后用实际租约核对每代只提交一次。 */
Links inspectFiles(pr::Kernel& kernel, State expected, const char* phase)
{
    const auto tree = checked(kernel.snapshot(pr::KernelView::Tree));
    const auto graph = checked(kernel.services().dependencyGraph());
    const auto node = [&](pr::InstanceId id) -> const pr::InstanceSnapshot& {
        const auto item = std::find_if(tree.instances.begin(), tree.instances.end(),
            [id](const auto& instance) { return instance.instance == id; });
        verify(item != tree.instances.end(), "declared consumer not in the instance tree");
        return *item;
    };
    Links links;
    for (const auto& entry : graph.instances) {
        const auto needs = [&](const char* key) {
            return std::any_of(entry.dependencies.begin(), entry.dependencies.end(),
                               [key](const auto& dependency) { return dependency.name == key; });
        };
        if (!needs(workspaceFilesKey)) continue;
        const auto& child = node(entry.instance);
        const auto& parent = node(child.parent);
        std::cout << "bindings phase=" << phase << " consumer=" << (needs(workspaceBrowserKey) ? "UI" : "Session")
                  << " parent=" << parent.instance.value() << "/" << parent.epoch
                  << " child=" << child.instance.value() << "/" << child.epoch
                  << " state=" << int(child.state) << " leases=" << child.committedLeases << std::endl;
        verify(parent.state == State::Active && child.state == expected, "unexpected optional dependency state");
        if (expected == State::Failed)
            verify(child.failure && child.failure->code == pr::ErrorCode::DependencyVersion, "wrong failure type");
        const auto dependencies = needs(workspaceBrowserKey) ? 2u : 1u;
        const auto leases = expected == State::Active ? dependencies : 0u;
        verify(child.committedLeases == leases, "missing or duplicate file subscription");
        if (!needs(workspaceBrowserKey)) links.session = parent.instance;
        links.children.emplace(child.instance, child.epoch);
        links.parents.emplace(parent.instance, parent.epoch);
    }
    verify(links.children.size() == 2 && links.parents.size() == 2, "expected one UI and one Session child");
    return links;
}
} // namespace

void InstalledHost::exerciseFileBindings(const QDir& packages)
{
    installChat(*this, packages, true);
    waitForBindings();
    const auto original = inspectFiles(*kernel_, State::Pending, "absent");
    verify(filesDetached(), "Files offered before installation");
    const QPointer<QPlainTextEdit> draft = chat()->findChild<QPlainTextEdit*>("LoomAiComposer");
    verify(draft, "no composer");
    draft->setPlainText("local draft 602");
    const auto retained = [&] {
        verify(draft && draft->toPlainText() == "local draft 602" && draft->isEnabled(), "lost direct draft");
    };
    // 同键错型让两个子实例首次激活失败。父实例保留，撤下错型提供者后不能假定自动重试。
    auto wrong = checked(kernel_->services().stage<int>({workspaceFilesKey}, std::make_shared<int>(1)));
    auto other = checked(kernel_->services().stage<int>({workspaceBrowserKey}, std::make_shared<int>(2)));
    checked(wrong.publish());
    checked(other.publish());
    until([&] {
        const auto tree = checked(kernel_->snapshot(pr::KernelView::Tree));
        return std::count_if(tree.instances.begin(), tree.instances.end(), [&](const auto& node) {
            return original.children.count(node.instance) && node.state == State::Failed;
        }) == 2;
    }, "file observers did not report both wrong types");
    waitForBindings();
    const auto failed = inspectFiles(*kernel_, State::Failed, "wrong-type");
    verify(failed.parents == original.parents && failed.children == original.children, "parent changed on failure");
    retained();
    for (const auto* provider : {&wrong, &other}) {
        checked(provider->retire());
        settled(provider->whenUnused());
        checked(provider->release());
    }
    const auto files = QStringLiteral("org.loom.ai.tool.files");
    install(packages.filePath("loom_ai_tool_files.pluginpkg"), files);
    waitForBindings();
    const auto blocked = inspectFiles(*kernel_, State::Failed, "corrected");
    verify(blocked.children == original.children && blocked.parents == original.parents, "unexpected automatic retry");
    retained();

    // 公开包没有暴露子句柄。通过真实扩展管理显式重建两个失败的消费者。
    draft->clear();
    for (const auto* id : {"org.loom.ai.ui", "org.loom.ai.session"}) setEnabled(id, false);
    for (const auto* id : {"org.loom.ai.session", "org.loom.ai.ui"}) setEnabled(id, true);
    showChat();
    waitForBindings();
    const auto active = inspectFiles(*kernel_, State::Active, "recovered");
    verify(chat()->findChildren<QWidget*>("loomAiFilePanel").size() == 1, "recovery duplicated the file panel");
    const auto old = service<WorkspaceBrowserPort>({workspaceBrowserKey});
    const QPointer<QPlainTextEdit> composer = chat()->findChild<QPlainTextEdit*>("LoomAiComposer");
    verify(composer, "lost composer");
    composer->setPlainText("unsent data 603");
    setEnabled(files, false);
    waitForBindings();
    const auto waiting = inspectFiles(*kernel_, State::Pending, "withdrawn");
    verify(waiting.parents == active.parents && waiting.children == active.children && filesDetached(),
           "optional withdrawal retired a parent");
    setEnabled(files, true);
    waitForBindings();
    const auto late = inspectFiles(*kernel_, State::Active, "late");
    auto next = active.children;
    for (auto& entry : next) ++entry.second;
    verify(late.parents == active.parents && late.children == next &&
           composer && composer->toPlainText() == "unsent data 603", "late service reset the conversation");
    verify(!old.withService([](WorkspaceBrowserPort&) {}).hasValue(), "retired file reference was reused");
    // 同一会话重建桌面时移交文字。会话换代后不能再恢复上一代的输入。
    detachDesktop();
    verify(!composer, "desktop detached with the old composer still alive");
    reattachDesktop();
    showChat();
    waitForBindings();
    const QPointer<QPlainTextEdit> remounted = chat()->findChild<QPlainTextEdit*>("LoomAiComposer");
    verify(remounted && remounted->toPlainText() == "unsent data 603", "desktop remount lost the session draft");
    const auto desktop = inspectFiles(*kernel_, State::Active, "desktop");
    verify(desktop.parents == active.parents && desktop.children == late.children &&
           chat()->findChildren<QWidget*>("loomAiFilePanel").size() == 1, "desktop remount duplicated a binding");
    const auto session = service<SessionPort>({sessionKey});
    setEnabled("org.loom.ai.llm", false);
    waitForBindings();
    const auto tree = checked(kernel_->snapshot(pr::KernelView::Tree));
    const auto pending = std::find_if(tree.instances.begin(), tree.instances.end(),
        [&](const auto& node) { return node.instance == active.session; });
    verify(pending != tree.instances.end() && pending->state == State::Pending &&
           !chat() && !published<SessionPort>(sessionKey), "strong dependency loss did not suspend the session");
    verify(!remounted, "retired session kept its composer");
    std::cout << "bindings phase=gateway-off parent=" << pending->instance.value() << "/"
              << pending->epoch << " pending" << std::endl;
    setEnabled("org.loom.ai.llm", true);
    showChat();
    waitForBindings();
    verify(!session.withService([](SessionPort&) {}).hasValue(), "old session binding revived");
    const auto* fresh = chat()->findChild<QPlainTextEdit*>("LoomAiComposer");
    verify(fresh && fresh->toPlainText().isEmpty(), "draft leaked into a new session epoch");
    const auto restored = inspectFiles(*kernel_, State::Active, "gateway");
    auto parents = active.parents;
    ++parents.at(active.session);
    verify(restored.parents == parents && restored.session == active.session,
           "gateway recovery did not advance precisely one session epoch");
}
