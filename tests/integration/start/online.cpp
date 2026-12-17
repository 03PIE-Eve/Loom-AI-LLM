/** @file online.cpp
 * @brief 使用正式工作区管理器从 GitHub 下载、比对并提交整组独立发行包。
 */
#include "../installed_host.hpp"

#include <QCoreApplication>
#include <QDir>
#include <algorithm>
#include <iostream>

namespace {
using plugin_runtime::ui::ExtensionPreview;

/** @brief 只重试已结束的 GitHub 读请求，安装提交和内容校验始终只执行一次。 */
template<class Start>
auto readFromGitHub(Start start)
{
    constexpr int maxAttempts = 3;
    for (int attempt = 1; ; ++attempt) {
        const auto task = start();
        until([&] { return task.isReady(); }, "download timed out", 180000);
        const auto result = task.tryResult();
        if (result->hasValue()) return result->value();

        // 工作台契约 8 只在本地化消息末尾附加 WinHTTP 原生错误号。
        const auto& error = result->error();
        if (attempt == maxAttempts || error.code != plugin_runtime::ErrorCode::ConfigIo ||
            error.phase != "github-releases" ||
            !QString::fromStdString(error.message).endsWith(QLatin1String(" (12002)")))
            throw std::runtime_error(error.message);
        std::cout << "GitHub timeout (12002), retry " << attempt << '/' << maxAttempts - 1 << std::endl;
    }
}

/** @brief 审阅全部下载文件后才提交，防止用不同版本的配套伪造通过记录。 */
void compareArchive(const ExtensionPreview& local, const ExtensionPreview& online)
{
    verify(online.download && online.item.id == local.item.id && online.item.version == local.item.version &&
           online.sha256 == local.sha256 && online.selected && online.optional == local.optional &&
           online.companions.size() == local.companions.size(), "online release differs from tested bundle");
    for (const auto& expected : local.companions) {
        const auto found = std::find_if(online.companions.begin(), online.companions.end(),
            [&](const auto& item) { return item.item.id == expected.item.id; });
        verify(found != online.companions.end(), "missing online companion");
        compareArchive(expected, *found);
    }
}
} // namespace

void InstalledHost::exerciseOnline(const QDir& packages)
{
    QStringList roots{"LLM", "Agent", "Tool-Files", "Tool-Materials"};
    if (packages.exists("loom_ai_capability_bridge.pluginpkg")) roots.append("Capability-Bridge");
    std::cout << "GitHub PID=" << QCoreApplication::applicationPid() << std::endl;
    for (const auto& root : roots) {
        const auto file = "loom_ai_" + root.toLower().replace('-', '_') + ".pluginpkg";
        const auto local = settled(previewPackage(packages.filePath(file)));
        std::cout << "Find " << file.toStdString() << " " << local.item.version.toStdString() << std::endl;
        const auto repository = "https://github.com/03PIE-Eve/Loom-AI-" + root;
        const auto releases = readFromGitHub([&] { return controls_->findGitHub(repository); });
        const auto match = std::find_if(releases.begin(), releases.end(), [&](const auto& release) {
            return release.moduleId == local.item.id && release.version == local.item.version &&
                   release.sha256 == local.sha256 && release.name == file && release.repositoryId > 0;
        });
        verify(match != releases.end(), "no published release matching tested SHA-256");
        std::cout << "Preview " << file.toStdString() << std::endl;
        const auto online = readFromGitHub([&] { return controls_->previewGitHub(*match, {}, {}); });
        compareArchive(local, online);
        settled(installReviewed(online));
        waitForBindings();
        auto check = [&](const ExtensionPreview& item) {
            const auto actual = installed(item.item.id);
            verify(actual.packageHash == item.sha256 && actual.version == item.item.version,
                   "installed package differs from online review");
            std::cout << actual.id.toStdString() << " " << actual.version.toStdString() << " "
                      << actual.packageHash.toStdString() << std::endl;
        };
        check(online);
        for (const auto& companion : online.companions) check(companion);
    }
    showChat();
}
