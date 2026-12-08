#include "installed_files.hpp"
#include "installed_host.hpp"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBrowser>
#include <QTreeWidget>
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
    auto* found = host.chat()->findChild<T*>(name);
    verify(found != nullptr, name);
    return found;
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

void selectWorkspace(InstalledHost& host, const QString& name)
{
    auto* combo = widget<QComboBox>(host,"loomAiWorkspace");
    const auto index = combo->findText(name);
    verify(index >= 0, "workspace was not persisted");
    combo->setCurrentIndex(index);
    QMetaObject::invokeMethod(combo,"activated",Q_ARG(int,index));
}

void openPanel(InstalledHost& host)
{
    auto* browse = widget<QPushButton>(host,"loomAiBrowseFiles");
    until([&] { return browse->isVisible(); }, "Files panel unavailable in named workspace");
    if (!widget<QWidget>(host,"loomAiFilePanel")->isVisible()) browse->click();
}

void chooseRoot(InstalledHost& host, const QString& directory)
{
    widget<QPushButton>(host,"loomAiChooseWorkspaceRoot")->click();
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
    selectWorkspace(host,selectedWorkspace);
    openPanel(host);
    preview(host,selected,code);
    verify(entry(host,"foreign.md") == nullptr, "cold Files root crossed workspace boundary");
    host.capture(QDir(evidence).absoluteFilePath("files-reopened.png"));
    selectWorkspace(host,otherWorkspace);
    openPanel(host);
    preview(host,"foreign.md","LOOM_OTHER_ROOT_PRIVATE");
    verify(!entry(host,selected), "other workspace gained a listing from previous root");
    verify(QDir().rename(first, root.absoluteFilePath("previous-birch")) && root.mkpath("birch"),
           "cannot prepare same-path replacement directory");
    writeText(QDir(first).absoluteFilePath("replacement.md"), "LOOM_REPLACED_ROOT_PRIVATE\n");
    selectWorkspace(host,selectedWorkspace);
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
