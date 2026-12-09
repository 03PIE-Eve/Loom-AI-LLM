#include "installed_files.hpp"
#include "installed_chat.hpp"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVersionNumber>
#include <algorithm>
#include <iostream>

namespace {
const QString selectedWorkspace = QStringLiteral("Birch records");
const QString otherWorkspace = QStringLiteral("Fir records");
const QString code = QStringLiteral("8147302659");
const QString selected = QStringLiteral("selected.md");

template<class T>
T* widget(InstalledHost& host, const char* name)
{
    return control<T>(host, name);
}

void writeText(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    verify(f.open(QIODevice::WriteOnly | QIODevice::NewOnly) && f.write(bytes) == bytes.size(),
           "cannot write isolated Files fixture");
}

void createWorkspace(InstalledHost& host, const QString& name)
{
    widget<QPushButton>(host,"loomAiWorkspaceActions")->click();
    widget<QAction>(host,"loomAiCreateWorkspace")->trigger();
    auto* dialog = widget<QInputDialog>(host,"loomAiWorkspaceName");
    dialog->setTextValue(name);
    dialog->accept();
    for (auto* menu : host.chat()->findChildren<QMenu*>()) menu->close();
    until([&] { return widget<QComboBox>(host,"loomAiWorkspace")->currentText() == name; },
          "new Files workspace was not selected");
}

void openPanel(InstalledHost& host)
{
    auto* browse = widget<QPushButton>(host,"loomAiBrowseFiles");
    until([&] { return browse->isVisible(); }, "Files panel unavailable in named workspace");
    if (!widget<QWidget>(host,"loomAiFilePanel")->isVisible()) browse->click();
    until([&] { return widget<QWidget>(host, "loomAiFilePanel")->isVisible(); }, "Files panel did not become visible");
}

void chooseRoot(InstalledHost& host, const QString& directory)
{
    until([&] {
        auto* choose = widget<QPushButton>(host, "loomAiChooseWorkspaceRoot");
        return choose->isVisible() && choose->isEnabled();
    }, "the current Files panel did not enable its folder picker");
    widget<QPushButton>(host, "loomAiChooseWorkspaceRoot")->click();
    auto* dialog = widget<QFileDialog>(host,"loomAiWorkspaceRootDialog");
    verify(QMetaObject::invokeMethod(dialog,"fileSelected",Qt::DirectConnection,Q_ARG(QString,directory)),
           "cannot select an explicit workspace directory");
    dialog->reject();
}

QTreeWidgetItem* entry(InstalledHost& host, const QString& name)
{
    const auto items = widget<QTreeWidget>(host,"loomAiFileTree")->findItems(name, Qt::MatchExactly | Qt::MatchRecursive);
    return items.isEmpty() ? nullptr : items.first();
}

void preview(InstalledHost& host, const QString& name, const QString& expected)
{
    until([&] { return entry(host,name) != nullptr; }, "selected workspace directory did not list its document");
    widget<QTreeWidget>(host,"loomAiFileTree")->setCurrentItem(entry(host,name));
    until([&] { return widget<QPlainTextEdit>(host,"loomAiFilePreview")->toPlainText().contains(expected) &&
        widget<QPushButton>(host,"loomAiAttachWorkspaceFile")->isEnabled(); }, "selected file preview mismatch");
}

void send(InstalledHost& host, const QString& question, const QString& expected)
{
    widget<QPlainTextEdit>(host,"loomAiPrompt")->setPlainText(question);
    auto* submit = widget<QPushButton>(host,"loomAiSend");
    until([&] { return submit->isEnabled(); }, "LLM composer unavailable");
    submit->click();
    until([&] {
        if (!widget<QPushButton>(host,"loomAiStop")->isHidden()) return false;
        for (auto* answer : host.chat()->findChildren<QTextBrowser*>())
            if (answer->toPlainText().contains(expected)) return true;
        return false;
    }, "no expected direct answer from local vLLM", 65000);
}
}

void selectInstalledWorkspace(InstalledHost& host, const QString& name)
{
    auto* combo = widget<QComboBox>(host,"loomAiWorkspace");
    const auto index = combo->findText(name);
    verify(index >= 0, "workspace was not persisted");
    combo->setCurrentIndex(index);
    QMetaObject::invokeMethod(combo,"activated",Q_ARG(int,index));
}

void openInstalledFilePanel(InstalledHost& host) { openPanel(host); }
void createInstalledWorkspace(InstalledHost& host, const QString& name) { createWorkspace(host, name); }
void chooseInstalledWorkspaceRoot(InstalledHost& host, const QString& directory) { chooseRoot(host, directory); }

void selectInstalledFile(InstalledHost& host, const QString& name)
{
    until([&] { return entry(host, name) != nullptr; }, "file missing from selected workspace tree");
    widget<QTreeWidget>(host, "loomAiFileTree")->setCurrentItem(entry(host, name));
}

void exerciseInstalledFiles(InstalledHost& host, const QString& filesPackage, const QString& trial,
                            const QString& evidence, bool reopen)
{
    const QDir root(trial);
    const auto first = root.absoluteFilePath("birch");
    const auto second = root.absoluteFilePath("fir");
    if (!reopen) {
        verify(root.mkpath("birch") && root.mkpath("fir"), "cannot create workspace directories");
        writeText(QDir(first).absoluteFilePath(selected), "The selected verification code is " + code.toUtf8() + ".\n");
        writeText(QDir(first).absoluteFilePath("neighbor.md"), "LOOM_NEIGHBOR_PRIVATE\n");
        writeText(QDir(second).absoluteFilePath("foreign.md"), "LOOM_OTHER_ROOT_PRIVATE\n");
        createWorkspace(host, otherWorkspace);
        verify(widget<QPushButton>(host,"loomAiBrowseFiles")->isHidden(), "uninstalled Files plugin advertised browsing");
        send(host, QStringLiteral("What is seven times nine? Answer with digits only."), QStringLiteral("63"));
        const auto digest = host.install(filesPackage, QStringLiteral("org.loom.ai.tool.files"));
        std::cout << "org.loom.ai.tool.files " << digest.toStdString() << '\n';
        openPanel(host);
        chooseRoot(host, second);
        preview(host, "foreign.md", "LOOM_OTHER_ROOT_PRIVATE");
        createWorkspace(host, selectedWorkspace);
        openPanel(host);
        until([&] { return !entry(host,"foreign.md") && widget<QPlainTextEdit>(host,"loomAiFilePreview")->toPlainText().isEmpty(); },
              "workspace change retained another root's preview");
        chooseRoot(host, first);
        preview(host, "neighbor.md", "LOOM_NEIGHBOR_PRIVATE");
        preview(host, selected, code);
        host.capture(QDir(evidence).absoluteFilePath("files-local-preview.png"));
        widget<QPushButton>(host,"loomAiAttachWorkspaceFile")->click();
        auto* grant = widget<QCheckBox>(host,"loomAiAllowMaterialUpload");
        verify(grant->isVisible() && !grant->isChecked(), "adding a browser file granted model upload");
        grant->click();
        send(host, QStringLiteral("Reply with only the numeric verification code from the selected document."), code);
        return;
    }
    selectInstalledWorkspace(host,selectedWorkspace);
    openPanel(host);
    preview(host,selected,code);
    verify(entry(host,"foreign.md") == nullptr, "cold Files root crossed workspace boundary");
    host.capture(QDir(evidence).absoluteFilePath("files-reopened.png"));
    selectInstalledWorkspace(host,otherWorkspace);
    openPanel(host);
    preview(host,"foreign.md","LOOM_OTHER_ROOT_PRIVATE");
    verify(!entry(host,selected), "other workspace gained a listing from previous root");
    verify(QDir().rename(first, root.absoluteFilePath("previous-birch")) && root.mkpath("birch"),
           "cannot prepare same-path replacement directory");
    writeText(QDir(first).absoluteFilePath("replacement.md"), "LOOM_REPLACED_ROOT_PRIVATE\n");
    selectInstalledWorkspace(host,selectedWorkspace);
    openPanel(host);
    until([&] {
        const auto status = host.chat()->findChildren<QLabel*>();
        return std::any_of(status.cbegin(),status.cend(),[](const QLabel* label) {
            return label->isVisible() && label->text().contains("root was replaced", Qt::CaseInsensitive);
        });
    }, "replacement directory did not report an identity mismatch");
    verify(!entry(host,"replacement.md") && !widget<QPushButton>(host,"loomAiAttachWorkspaceFile")->isEnabled(),
           "same-path replacement root became readable without reselection");
    widget<QPushButton>(host,"loomAiClearWorkspaceRoot")->click();
    until([&] { return !widget<QPushButton>(host,"loomAiClearWorkspaceRoot")->isEnabled(); },
          "clearing file association did not settle");
}

void stageInstalledReviewUpgrade(InstalledHost& host, const QString& oldFiles, const QString& files,
                                const QString& directory, const QString& workspace, const QString& evidence)
{
    const auto module = QStringLiteral("org.loom.ai.tool.files");
    createWorkspace(host, workspace);
    auto* review = widget<QCheckBox>(host, "loomAiReviewThisTurn");
    verify(!review->isVisible(), "standalone LLM advertised file review");
    const auto oldHash = host.install(oldFiles, module);
    openPanel(host);
    chooseRoot(host, directory);
    until([&] { return entry(host, "notes") && widget<QLineEdit>(host, "loomAiFileSearchQuery")->isVisible(); },
          "older Files package did not provide browsing and search");
    verify(!review->isVisible(), "older Files package advertised file review after choosing a directory");
    host.capture(QDir(evidence).filePath("review-legacy-files.png"));
    const auto hash = host.install(files, module);
    verify(hash != oldHash && host.installed(module).pending, "upgrading Files did not stage a new module");
}

void stageInstalledMediaUpgrade(InstalledHost& host, const QString& directory, const QString& workspace, const QString& evidence)
{
    createWorkspace(host, workspace);
    verify(!widget<QPushButton>(host, "loomAiBrowseFiles")->isVisible(), "standalone LLM exposed a new Files panel");
    send(host, "What is nine squared? Answer with digits only.", "81");
    const auto module = QStringLiteral("org.loom.ai.tool.files");
    const auto oldHash = host.install(qEnvironmentVariable("LOOM_AI_TEST_MEDIA_PRIOR_FILES"), module);
    const auto oldVersion = QVersionNumber::fromString(host.installed(module).version);
    std::cout << module.toStdString() << " legacy " << oldVersion.toString().toStdString() << " "
              << oldHash.toStdString() << std::endl;
    openPanel(host);
    chooseRoot(host, directory);
    preview(host, "notes.md", "MEDIA_PRIVATE_MARKDOWN");
    selectInstalledFile(host, "swatches.png");
    auto* status = widget<QLabel>(host, "loomAiFileStatus");
    until([&] { return status->text().contains(QStringLiteral("Files 插件")); }, "older Files package did not report unavailable media");
    verify(!widget<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled() &&
           !widget<QPushButton>(host, "loomAiMediaRefresh")->isEnabled(), "binary media controls active with older Files");
    host.capture(QDir(evidence).filePath("media-legacy-files.png"));
    const auto hash = host.install(qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), module);
    const auto staged = host.installed(module);
    verify(hash != oldHash && staged.pending && QVersionNumber::fromString(staged.version) > oldVersion,
           "Files media upgrade did not stage a newer package");
}

void exerciseInstalledFileSearch(InstalledHost& host, const QString& currentFiles, const QString& earlierFiles,
                                 const QString& trial, const QString& evidence, bool reopen)
{
    const QDir fixture(trial);
    const auto records = fixture.filePath("records");
    const auto module = QStringLiteral("org.loom.ai.tool.files");
    const auto name = QStringLiteral("Search records");
    if (!reopen) {
        const auto installed = host.install(earlierFiles, module);
        createWorkspace(host, name);
        openPanel(host);
        chooseRoot(host, records);
        preview(host, "browse.md", "LEGACY_BROWSER_ONLY");
        verify(!widget<QLineEdit>(host, "loomAiFileSearchQuery")->isVisible(), "legacy Files advertised content search");
        host.capture(QDir(evidence).filePath("search-legacy-browser.png"));
        const auto replacement = host.install(currentFiles, module);
        verify(installed != replacement && host.installed(module).pending, "upgrading the resident Files module did not stage a replacement");
        std::cout << module.toStdString() << " " << installed.toStdString() << " -> " << replacement.toStdString() << '\n';
        return;
    }
    verify(!host.installed(module).pending, "restart did not load the upgraded Files package");
    selectInstalledWorkspace(host, name);
    openPanel(host);
    auto* query = widget<QLineEdit>(host, "loomAiFileSearchQuery");
    until([&] { return query->isVisible() && entry(host, "north"); }, "Files upgrade lost its root or search service");
    auto* hits = widget<QListWidget>(host, "loomAiFileSearchHits");
    auto* run = widget<QPushButton>(host, "loomAiRunFileSearch");
    auto* status = widget<QLabel>(host, "loomAiFileSearchStatus");
    const auto search = [&](int count) {
        run->click();
        until([&] { return hits->isVisible() && hits->count() == count &&
                           status->text().contains(QStringLiteral("%1 处匹配").arg(count)); },
              "search returned the wrong visible result count");
    };
    const auto rowFor = [&](const QString& relative, int line) {
        const auto prefix = QStringLiteral("%1 · 第 %2 行").arg(relative).arg(line);
        const auto found = hits->findItems(prefix, Qt::MatchStartsWith);
        verify(found.size() == 1, "search result lost its relative file or source line number");
        return hits->row(found.first());
    };
    const auto openAt = [&](int line, const QString& content) {
        hits->setCurrentRow(rowFor("north/entry.md", line));
        widget<QPushButton>(host, "loomAiOpenFileHit")->click();
        auto* preview = widget<QPlainTextEdit>(host, "loomAiFilePreview");
        until([&] {
            const auto cursor = preview->textCursor();
            return cursor.blockNumber() + 1 == line && cursor.selectedText() == "JuniperTrail" &&
                   preview->toPlainText().contains(content) && widget<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled();
        }, "open match did not select the term on the verified file line");
    };
    query->setText("junipertrail");
    search(2);
    rowFor("south/entry.md", 2);
    openAt(3, "OLD_PRIVATE_339");
    host.capture(QDir(evidence).filePath("search-entire-workspace.png"));
    widget<QTreeWidget>(host, "loomAiFileTree")->setCurrentItem(entry(host, "north"));
    widget<QComboBox>(host, "loomAiFileSearchScope")->setCurrentIndex(1);
    search(1);
    openAt(3, "OLD_PRIVATE_339");
    const auto target = QDir(records).filePath("north/entry.md");
    verify(QFile::rename(target, fixture.filePath("original.md")) && QFile::copy(fixture.filePath("revised.md"), target),
           "could not replace the isolated file between search and preview");
    widget<QPushButton>(host, "loomAiOpenFileHit")->click();
    until([&] { return widget<QLabel>(host, "loomAiFileStatus")->text().contains(QStringLiteral("请重新搜索")); },
          "opening a replaced match did not request a new search");
    verify(widget<QPlainTextEdit>(host, "loomAiFilePreview")->toPlainText().isEmpty() &&
           !widget<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled(), "stale bytes remained available");
    host.capture(QDir(evidence).filePath("search-stale.png"));
    search(1);
    openAt(4, "84627019");
    host.capture(QDir(evidence).filePath("search-scoped-line.png"));
    widget<QPushButton>(host, "loomAiAttachWorkspaceFile")->click();
    auto* grant = widget<QCheckBox>(host, "loomAiAllowMaterialUpload");
    const auto question = QStringLiteral("Reply with only the verification number from the selected file.");
    widget<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(question);
    verify(grant->isVisible() && !grant->isChecked() && !widget<QPushButton>(host, "loomAiSend")->isEnabled(),
           "attaching a search hit bypassed the explicit upload choice");
    grant->click();
    writeText(fixture.filePath("sending"), "approved");
    send(host, question, "84627019");
}
