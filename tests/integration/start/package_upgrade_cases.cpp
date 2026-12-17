#include "package_upgrade_cases.hpp"
#include "../installed_host.hpp"
#include <loom_ai/compaction.hpp>
#include <loom_ai/history_search_session.hpp>
#include <loom_ai/model_catalog.hpp>
#include <plugin_runtime/loader/qt_store.hpp>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QVersionNumber>
#include <algorithm>
#include <iostream>

namespace {
namespace pr = plugin_runtime;
namespace ports = loom_ai::ports;
using Preview = pr::ui::ExtensionPreview;
using Enablement = pr::ui::ExtensionEnablement;
constexpr auto llm = "org.loom.ai.llm";
constexpr auto ui = "org.loom.ai.ui";
constexpr auto session = "org.loom.ai.session";
constexpr auto compaction = "org.loom.ai.compaction";
constexpr auto rootFile = "loom_ai_llm.pluginpkg";
constexpr auto uiFile = "loom_ai_ui.pluginpkg";
constexpr auto sessionFile = "loom_ai_session.pluginpkg";
constexpr auto compactionFile = "loom_ai_compaction.pluginpkg";

pr::loader::ParsedConfiguration readWorkspace(const QDir& workspace)
{
    const auto disk = checked(pr::loader::readConfigurationFile(workspace.absoluteFilePath("session.yaml")));
    return checked(pr::loader::parseConfiguration(disk.text));
}

template<class T>
void rejected(const pr::Task<T>& task, const char* message)
{
    until([&] { return task.isReady(); }, "package rejection did not settle");
    verify(!task.tryResult()->hasValue(), message);
}

const Preview& companion(const Preview& review, const QString& id)
{
    const auto& items = review.companions;
    const auto match = std::find_if(items.begin(), items.end(), [&](const auto& row) { return row.item.id == id; });
    verify(match != items.end(), "review omitted a companion");
    return *match;
}

void verifyRefusals(InstalledHost& host, const QDir& previous, const QDir& workspace)
{
    // Only change copies made for this attempt. Source packages can be reused by other tests.
    QTemporaryDir stage(workspace.absoluteFilePath("review-XXXXXX"));
    verify(stage.isValid(), "cannot stage the local package set");
    const auto copy = [&](const QString& name) {
        verify(QFile::copy(previous.filePath(name), stage.filePath(name)), "cannot copy a local test package");
    };
    copy(rootFile);
    copy(uiFile);
    const auto path = stage.filePath(rootFile);
    rejected(host.previewPackage(path), "missing required Session did not block review");
    copy(sessionFile);
    const auto partial = settled(host.previewPackage(path));
    const auto& absent = companion(partial, compaction);
    verify(absent.optional && !absent.selected && absent.sha256.isEmpty(), "absent optional package was selected");
    copy(compactionFile);
    const auto whole = settled(host.previewPackage(path));
    auto invalid = whole;
    for (auto& item : invalid.companions) if (item.item.id == session) item.selected = false;
    rejected(host.installReviewed(invalid), "required Session could be deselected");
    QFile changed(stage.filePath(compactionFile));
    verify(changed.open(QIODevice::Append) && changed.write("changed") == 7 && changed.flush(),
           "cannot change the reviewed test copy");
    changed.close();
    rejected(host.installReviewed(whole), "modified companion accepted after review");
    for (const auto id : {llm, ui, session, compaction})
        verify(!host.hasExtension(id), "failed review left a partial installation or workspace reference");
    std::cout << "Missing, deselected and changed companions left the workspace empty.\n";
}

void verifyActive(InstalledHost& host, const QDir& packages, const QString& file, const QString& id)
{
    const auto expected = settled(host.previewPackage(packages.filePath(file)));
    const auto item = host.installed(id);
    verify(expected.item.id == id && item.packageHash == expected.sha256 &&
           item.version == expected.item.version && !item.pending && item.instances == 1 &&
           item.enablement == Enablement::Enabled && host.activeModuleVersion(id) == item.version,
           "reopened workspace did not activate the expected archive and native generation");
}

void verifyColdProfile(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace)
{
    verify(QStandardPaths::isTestModeEnabled(), "reopen requires the isolated test profile");
    const auto source = readWorkspace(workspace);
    const auto& entries = source.structure().entries();
    const auto& sessionEntry = entries.at("loom.ai.session");
    const auto config = QJsonDocument::fromJson(QByteArray::fromStdString(sessionEntry.config));
    verify(entries.size() == 4 && entries.at("loom.ai.compaction").disabled && !sessionEntry.disabled &&
           (sessionEntry.config.empty() || (config.isObject() && !config.object().contains("historyDir"))),
           "reopen restored the removed history setting or changed the disabled instance");
    host.showChat();
    verifyActive(host, packages, rootFile, llm);
    verify(host.published<ports::ModelCatalogPort>(ports::modelCatalogKey),
           "new LLM did not publish its model catalog");
    const auto disabled = host.installed(compaction);
    verify(disabled.packageHash == settled(host.previewPackage(previous.filePath(compactionFile))).sha256 &&
           !disabled.pending && disabled.instances == 1 && disabled.enablement == Enablement::Disabled &&
           host.activeModuleVersion(compaction).isEmpty() && !host.published<ports::CompactionPort>(ports::compactionKey),
           "disabled Compaction changed or activated on restart");
}
}

void exercisePackageUpgrade(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace)
{
    verify(QStandardPaths::isTestModeEnabled(), "the package test requires a test profile");
    for (const auto id : {llm, ui, session, compaction})
        verify(!host.hasExtension(id), "the package test requires an empty workspace");
    verifyRefusals(host, previous, workspace);

    const auto initial = settled(host.previewPackage(previous.filePath(rootFile)));
    verify(initial.item.id == llm && initial.installedHash.isEmpty() && initial.companions.size() == 3,
           "the initial review must contain LLM and three companions");
    for (const auto id : {ui, session, compaction}) {
        const auto& item = companion(initial, id);
        verify(item.optional == (item.item.id == compaction) && item.selected && !item.reuse &&
               !item.download && !item.sha256.isEmpty(), "unexpected initial selection or source");
    }
    settled(host.installReviewed(initial));
    verify(host.installed(llm).packageHash == initial.sha256, "wrong initial LLM archive");
    for (const auto& item : initial.companions)
        verify(host.installed(item.item.id).packageHash == item.sha256, "wrong initial companion archive");
    const auto read = [&] { return readWorkspace(workspace); };
    const auto defaults = read().structure().entries().at("loom.ai.session").config;
    host.showChat();
    host.setEnabled(compaction, false);
    const auto directory = workspace.absoluteFilePath("upgrade-history");
    host.configureHistory(directory);
    const auto before = read();
    const auto& saved = before.structure().entries();
    verify(saved.size() == 4 && saved.at("loom.ai.compaction").disabled &&
           QJsonDocument::fromJson(QByteArray::fromStdString(saved.at("loom.ai.session").config))
               .object().value("historyDir").toString() == directory,
           "test configuration was not saved");

    const auto update = settled(host.previewPackage(packages.filePath(rootFile)));
    verify(update.item.id == llm && update.installedHash == initial.sha256 && update.sha256 != initial.sha256 &&
           QVersionNumber::fromString(update.item.version) > QVersionNumber::fromString(update.installedVersion) &&
           update.companions.size() == 3, "upgrade did not bind the installed and incoming LLM versions");
    for (const auto& item : initial.companions) {
        const auto& reuse = companion(update, item.item.id);
        verify(reuse.selected && reuse.reuse && reuse.installedHash == item.sha256 && reuse.sha256 == item.sha256,
               "upgrade did not reuse the installed compatible companion");
    }
    settled(host.installReviewed(update));
    const auto current = host.installed(llm);
    verify(current.packageHash == update.sha256 && current.version == update.item.version && current.pending,
           "new LLM archive must be selected for restart while its old DLL is resident");
    verify(host.activeModuleVersion(llm) == initial.item.version &&
           host.published<ports::ModelCatalogPort>(ports::modelCatalogKey),
           "resident gateway disappeared or changed before restart");
    rejected(host.installReviewed(update), "outdated update review was accepted twice");
    verify(host.installed(llm).packageHash == update.sha256 && read().normalizedYaml() == before.normalizedYaml(),
           "update changed the saved workspace or stale confirmation replaced the new package");
    for (const auto& item : initial.companions) {
        const auto selected = host.installed(item.item.id);
        verify(selected.packageHash == item.sha256 && selected.instances == 1 && !selected.pending &&
               selected.enablement == (item.item.id == compaction ? Enablement::Disabled : Enablement::Enabled),
               "upgrade changed a reused package, its instance count or its enabled state");
    }
    std::cout << "Updated LLM from " << initial.item.version.toStdString() << " to " << current.version.toStdString()
              << " pending restart. Reused UI, Session and disabled Compaction.\n";

    // Exercise only per-workspace actions. No deletion of plugin data or system credentials.
    const auto original = previous.filePath(sessionFile);
    host.remove(session);
    verify(host.hasExtension(session) && read().normalizedYaml() == before.normalizedYaml() &&
           settled(host.previewPackage(original)).installedHash.isEmpty(), "keep-settings uninstall lost its reference");
    host.install(original, session);
    verify(read().normalizedYaml() == before.normalizedYaml() && host.installed(session).instances == 1,
           "reinstall did not restore the original Session instance");
    host.showChat();
    host.remove(session, true);
    const auto cleared = read();
    verify(!host.hasExtension(session) && !cleared.structure().entries().count("loom.ai.session") &&
           !cleared.structure().modules().count(session) && cleared.structure().entries().size() == 3,
           "workspace removal left Session references or removed another plugin");
    host.install(original, session);
    const auto fresh = read();
    const auto& entries = fresh.structure().entries();
    verify(entries.size() == 4 && entries.at("loom.ai.session").config == defaults &&
           defaults != saved.at("loom.ai.session").config &&
           !entries.at("loom.ai.session").disabled && entries.at("loom.ai.compaction").disabled &&
           host.installed(session).instances == 1 && host.installed(llm).packageHash == update.sha256,
           "fresh installation revived old settings or changed unrelated plugins");
    host.showChat();
    std::cout << "Reinstalled Session with retained settings, then removed workspace references and restored defaults.\n";
}

void verifyPackageReopened(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace)
{
    verifyColdProfile(host, previous, packages, workspace);
    verifyActive(host, previous, uiFile, ui);
    verifyActive(host, previous, sessionFile, session);
    const auto activeSession = host.activeModuleVersion(session);
    verify(host.published<ports::HistorySearchSessionPort>(ports::historySearchSessionKey),
           "the compatible Session lost its history service");
    std::cout << "Reopened the upgraded LLM with model discovery and the original compatible UI and Session.\n";

    const auto before = readWorkspace(workspace);
    const auto upgrade = [&](const QString& file, const QString& id) {
        const auto active = host.installed(id);
        const auto review = settled(host.previewPackage(packages.filePath(file)));
        verify(review.item.id == id && review.installedHash == active.packageHash && review.sha256 != active.packageHash &&
               QVersionNumber::fromString(review.item.version) > QVersionNumber::fromString(active.version),
               "individual package upgrade did not bind the installed and newer version");
        settled(host.installReviewed(review));
        const auto next = host.installed(id);
        verify(next.pending && next.packageHash == review.sha256 && next.version == review.item.version &&
               host.activeModuleVersion(id) == active.version, "resident companion was not staged for the next process");
    };
    upgrade(uiFile, ui);
    upgrade(sessionFile, session);
    verify(readWorkspace(workspace).normalizedYaml() == before.normalizedYaml() &&
           host.activeModuleVersion(session) == activeSession &&
           host.published<ports::HistorySearchSessionPort>(ports::historySearchSessionKey),
           "pending companion update changed the workspace or its active Session");
    std::cout << "Staged independent UI and Session upgrades while the original modules were still active.\n";
}

void verifyCompanionsReopened(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace)
{
    verifyColdProfile(host, previous, packages, workspace);
    verifyActive(host, packages, uiFile, ui);
    verifyActive(host, packages, sessionFile, session);
    verify(host.published<ports::HistorySearchSessionPort>(ports::historySearchSessionKey),
           "new Session did not publish history search");
    std::cout << "Reopened the upgraded UI and Session with history search, default history and Compaction disabled.\n";
}

/** @brief 两组必需配套均已越出旧区间时，替换根包与全部配套并核对真实重开。 */
void exerciseBundleUpgrade(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace,
                           bool reopened)
{
    constexpr auto agent = "org.loom.ai.agent";
    constexpr auto harness = "org.loom.ai.harness";
    constexpr auto agentFile = "loom_ai_agent.pluginpkg";
    const auto history = workspace.absoluteFilePath("bundle-history");
    if (reopened) {
        host.waitForBindings();
        verifyActive(host, packages, rootFile, llm);
        verifyActive(host, packages, uiFile, ui);
        verifyActive(host, packages, sessionFile, session);
        verifyActive(host, packages, compactionFile, compaction);
        verifyActive(host, packages, agentFile, agent);
        verifyActive(host, packages, "loom_ai_harness.pluginpkg", harness);
        const auto config = readWorkspace(workspace).structure().entries().at("loom.ai.session").config;
        verify(QJsonDocument::fromJson(QByteArray::fromStdString(config)).object().value("historyDir") == history,
               "bundle restart lost history directory");
        host.showChat();
        std::cout << "Reopened both bundles with six current modules and the original history directory.\n";
        return;
    }

    host.install(previous.filePath(rootFile), llm);
    host.install(previous.filePath(agentFile), agent);
    host.waitForBindings();
    host.showChat();
    host.configureHistory(history);
    const auto before = readWorkspace(workspace).normalizedYaml();
    const auto upgrade = [&](const QString& file, const QStringList& ids) {
        const auto review = settled(host.previewPackage(packages.filePath(file)));
        verify(review.companions.size() == ids.size() - 1, "missing coordinated upgrades");
        for (const auto& id : ids) {
            const auto& item = id == ids.first() ? review : companion(review, id);
            const auto resident = host.installed(id);
            verify(item.item.id == id && item.selected && !item.reuse && !item.download &&
                   item.installedHash == resident.packageHash && item.sha256 != resident.packageHash &&
                   QVersionNumber::fromString(item.item.version) > QVersionNumber::fromString(resident.version) &&
                   host.activeModuleVersion(id) == resident.version, "wrong bundle replacement preview");
        }
        settled(host.installReviewed(review));
        rejected(host.installReviewed(review), "bundle confirmation replayed");
        for (const auto& id : ids) {
            const auto& item = id == ids.first() ? review : companion(review, id);
            const auto staged = host.installed(id);
            std::cout << id.toStdString() << " active=" << host.activeModuleVersion(id).toStdString()
                      << " installed=" << staged.version.toStdString() << " pending=" << staged.pending << '\n';
            verify(staged.pending && staged.packageHash == item.sha256 && staged.version == item.item.version &&
                   staged.instances == 1 && host.activeModuleVersion(id) == item.installedVersion,
                   "bundle changed a running module or did not stage a companion");
        }
        verify(readWorkspace(workspace).normalizedYaml() == before, "bundle update changed workspace entries");
    };
    upgrade(rootFile, {llm, ui, session, compaction});
    upgrade(agentFile, {agent, harness});
}
