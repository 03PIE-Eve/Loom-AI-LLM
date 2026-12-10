#include "installed_files.hpp"
#include "installed_chat.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <iostream>

namespace {
const auto alpha = QStringLiteral("Directory reference Alpha");
const auto beta = QStringLiteral("Directory reference Beta");
const auto alphaRoot = QStringLiteral("rdir-private-alpha-root-491");
const auto betaRoot = QStringLiteral("rdir-private-beta-root-491");
const auto standalone = QStringLiteral("RDIR_STANDALONE_491 literal @unmanaged");
const auto prefix = QStringLiteral("RDIR_DIRECTORY_491 ");
const auto prompt = prefix + QStringLiteral("@\"allowed/chapter/Sprint Notes/\"");
const auto acceptedReply = QStringLiteral("directory reference accepted 491");

QPlainTextEdit* editor(const InstalledHost& host)
{
    return control<QPlainTextEdit>(host, "loomAiPrompt");
}

QListWidget* compose(const InstalledHost& host, const QString& before, const QString& token)
{
    auto* input = editor(host);
    host.chat()->window()->activateWindow();
    input->setFocus();
    QCoreApplication::processEvents();
    verify(input->hasFocus(), "directory-reference editor did not accept keyboard focus");
    input->setPlainText(before);
    input->moveCursor(QTextCursor::End);
    input->insertPlainText(token);
    return control<QListWidget>(host, "loomAiComposerMenu");
}

QListWidgetItem* action(const QListWidget& menu, const QString& id)
{
    for (int i = 0; i < menu.count(); ++i) {
        auto* item = menu.item(i);
        if (item->data(Qt::UserRole).toString() == id) return item;
    }
    return nullptr;
}

QListWidgetItem* directory(const QListWidget& menu, const QString& path)
{
    return action(menu, QStringLiteral("directory:") + path);
}

QListWidgetItem* awaitDirectory(const QListWidget& menu, const QString& path)
{
    const auto missing = QStringLiteral("the composer did not show the requested directory: %1").arg(path).toUtf8();
    until([&] { return menu.isVisible() && directory(menu, path); }, missing.constData());
    auto* item = directory(menu, path);
    verify(item->text() == path.section('/', -1) + '/' && item->data(Qt::UserRole + 1).toString() == path,
           "the composer showed a directory without its exact relative identity");
    return item;
}

void press(const InstalledHost& host, QListWidget& menu, const QString& path, Qt::Key key)
{
    menu.setCurrentItem(awaitDirectory(menu, path));
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(editor(host), &event);
}

void click(QListWidget& menu, QListWidgetItem* item)
{
    menu.scrollToItem(item);
    const auto row = menu.visualItemRect(item);
    verify(row.isValid(), "directory row could not be clicked");
    const QPointF point(row.left() + 8, row.center().y());
    QMouseEvent down(QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent up(QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(menu.viewport(), &down);
    QApplication::sendEvent(menu.viewport(), &up);
}

void assignRoot(InstalledHost& host, const QString& name, const QString& path, const QString& firstEntry)
{
    createInstalledWorkspace(host, name);
    openInstalledFilePanel(host);
    chooseInstalledWorkspaceRoot(host, path);
    until([&] {
        return !control<QTreeWidget>(host, "loomAiFileTree")->findItems(firstEntry, Qt::MatchExactly | Qt::MatchRecursive).isEmpty();
    }, "directory-reference workspace root was not bound");
    control<QWidget>(host, "loomAiFilePanel")->hide();
}

void awaitAnswer(const InstalledHost& host, const QString& answer)
{
    until([&] { return answersWith(host, answer) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
          "the installed direct route did not complete the expected reply");
}

void showAlphaHistory(InstalledHost& host)
{
    selectInstalledWorkspace(host, alpha);
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] {
        return sessions->topLevelItemCount() == 1 &&
               !sessions->topLevelItem(0)->data(0, Qt::UserRole).toString().isEmpty();
    }, "the named workspace did not reopen its one admitted conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    awaitAnswer(host, acceptedReply);
    const auto bubbles = host.chat()->findChildren<QWidget*>(QStringLiteral("loomAiUserBubble"));
    verify(bubbles.size() == 1 && bubbles.front()->findChild<QLabel*>() &&
           bubbles.front()->findChild<QLabel*>()->text() == prompt,
           "cold history changed the rendered quoted directory reference");
}

void rejectStale(const InstalledHost& host, const QString& expectedDraft)
{
    auto* status = control<QLabel>(host, "loomAiStatus");
    auto* send = control<QPushButton>(host, "loomAiSend");
    const auto previous = status->text();
    verify(editor(host)->toPlainText() == expectedDraft && send->isEnabled(),
           "the previously selected reference was removed before validation on Send");
    send->click();
    until([&] {
        return status->isVisible() && status->text() != previous && status->text().contains(QStringLiteral("目录引用已失效")) &&
               editor(host)->toPlainText() == expectedDraft && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "stale directory validation did not report failure and preserve the draft");
}

void initialize(InstalledHost& host, const QString& filesPackage, const QDir& trial, const QDir& evidence)
{
    auto* menu = compose(host, {}, QStringLiteral("@"));
    verify(menu->isVisible() && action(*menu, QStringLiteral("file")) &&
           control<QPushButton>(host, "loomAiBrowseFiles")->isHidden(),
           "standalone LLM lost its existing local document action");
    submit(host, standalone);
    awaitAnswer(host, QStringLiteral("directory reference standalone 491"));

    const auto digest = host.install(filesPackage, QStringLiteral("org.loom.ai.tool.files"));
    std::cout << "org.loom.ai.tool.files " << digest.toStdString() << '\n';

    assignRoot(host, beta, trial.filePath(betaRoot), QStringLiteral("other-only"));
    menu = compose(host, {}, QStringLiteral("@"));
    auto* other = awaitDirectory(*menu, QStringLiteral("other-only"));
    verify(!directory(*menu, QStringLiteral("allowed")) && action(*menu, QStringLiteral("file")),
           "Beta suggested another root or dropped the local document action");
    click(*menu, other);
    verify(editor(host)->toPlainText() == QStringLiteral("@other-only/ "),
           "a clicked directory did not insert its canonical relative reference");

    assignRoot(host, alpha, trial.filePath(alphaRoot), QStringLiteral("allowed"));
    menu = compose(host, prefix, QStringLiteral("@"));
    awaitDirectory(*menu, QStringLiteral("allowed"));
    verify(!directory(*menu, QStringLiteral("other-only")) &&
           !directory(*menu, QStringLiteral("allowed/chapter")) && action(*menu, QStringLiteral("file")),
           "Alpha showed other roots, a descendant before drilling, or lost an existing action");
    editor(host)->insertPlainText(QStringLiteral("all"));
    press(host, *menu, QStringLiteral("allowed"), Qt::Key_Tab);
    verify(editor(host)->toPlainText() == prefix + QStringLiteral("@allowed/"),
           "Tab did not drill from the typed directory prefix");
    press(host, *menu, QStringLiteral("allowed/chapter"), Qt::Key_Right);
    verify(editor(host)->toPlainText() == prefix + QStringLiteral("@allowed/chapter/"),
           "Right did not continue into the next relative directory level");
    press(host, *menu, QStringLiteral("allowed/chapter/Sprint Notes"), Qt::Key_Return);
    verify(editor(host)->toPlainText() == prompt + ' ' && menu->isHidden() &&
           control<QPushButton>(host, "loomAiStop")->isHidden(),
           "Enter did not insert the quoted path into the draft without submitting it");
    host.capture(evidence.filePath(QStringLiteral("directory-reference-draft.png")));

    QFile allow(trial.filePath(QStringLiteral("directory-send-allowed")));
    verify(allow.open(QIODevice::WriteOnly | QIODevice::NewOnly), "could not mark the explicit Send boundary");
    allow.close();
    control<QPushButton>(host, "loomAiSend")->click();
    awaitAnswer(host, acceptedReply);
}
}

void exerciseInstalledDirectoryReference(InstalledHost& host, const QString& filesPackage, const QString& root,
                                         const QString& evidence, const QString& phase)
{
    const QDir trial(root);
    until([&] { return editor(host)->isEnabled(); }, "directory-reference history did not open");
    if (phase == QStringLiteral("directory-reference-init")) {
        initialize(host, filesPackage, trial, QDir(evidence));
        return;
    }

    showAlphaHistory(host);
    if (phase == QStringLiteral("directory-reference-reopen")) {
        host.capture(QDir(evidence).filePath(QStringLiteral("directory-reference-reopened.png")));
        const auto before = QStringLiteral("RDIR_REMOVED_491 ");
        auto* menu = compose(host, before, QStringLiteral("@gone"));
        press(host, *menu, QStringLiteral("gone"), Qt::Key_Return);
        verify(QDir(trial.filePath(alphaRoot)).rmdir(QStringLiteral("gone")),
               "could not remove the intentionally empty fixture directory");
        rejectStale(host, before + QStringLiteral("@gone/ "));
        return;
    }

    verify(phase == QStringLiteral("directory-reference-replaced-root"), "unexpected directory-reference phase");
    const auto before = QStringLiteral("RDIR_REPLACED_491 ");
    auto* menu = compose(host, before, QStringLiteral("@retain"));
    click(*menu, awaitDirectory(*menu, QStringLiteral("retained")));
    verify(QDir().rename(trial.filePath(alphaRoot), trial.filePath(QStringLiteral("rdir-old-alpha-root-491"))) &&
           trial.mkpath(alphaRoot + QStringLiteral("/retained")),
           "could not create a same-path replacement for the registered workspace root");
    rejectStale(host, before + QStringLiteral("@retained/ "));
}
