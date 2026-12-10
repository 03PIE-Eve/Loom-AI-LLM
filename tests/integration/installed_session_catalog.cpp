#include "installed_session_catalog.hpp"
#include "installed_chat.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
constexpr int workspaceGroupRole = Qt::UserRole + 5;
const auto rootId = QStringLiteral("catalog-root");
const auto childId = QStringLiteral("catalog-child");
const auto nestedId = QStringLiteral("catalog-nested");
const auto prefixId = QStringLiteral("catalog-prefix");
const auto noRootId = QStringLiteral("catalog-no-root");
const auto rootAnswer = QStringLiteral("Root catalog fixture answer.");
const auto nestedAnswer = QStringLiteral("Nested catalog location verified.");

QTreeWidget* catalog(const InstalledHost& host)
{
    return control<QTreeWidget>(host, "loomAiSessions");
}

QTreeWidgetItem* findItem(const InstalledHost& host, int role, const QString& id)
{
    for (QTreeWidgetItemIterator it(catalog(host)); *it; ++it) {
        const auto value = (*it)->data(0, role);
        if (value.isValid() && value.toString() == id) return *it;
    }
    return nullptr;
}

QTreeWidgetItem* group(const InstalledHost& host, const QString& id)
{
    return findItem(host, workspaceGroupRole, id);
}

QTreeWidgetItem* session(const InstalledHost& host, const QString& id)
{
    return findItem(host, Qt::UserRole, id);
}

void selectMode(const InstalledHost& host, const QString& mode)
{
    auto* picker = control<QComboBox>(host, "loomAiSessionCatalogMode");
    const int index = picker->findData(mode);
    verify(index >= 0, "the installed view picker lacks a catalog mode");
    picker->setCurrentIndex(index);
    verify(QMetaObject::invokeMethod(picker, "activated", Qt::DirectConnection, Q_ARG(int, index)),
           "could not activate the installed catalog view");
}

void selectWorkspace(const InstalledHost& host, const QString& id)
{
    auto* picker = control<QComboBox>(host, "loomAiWorkspace");
    const int index = id.isEmpty() ? 0 : picker->findData(id);
    verify(index >= 0, "workspace option unavailable in the catalog fixture");
    picker->setCurrentIndex(index);
    verify(QMetaObject::invokeMethod(picker, "activated", Qt::DirectConnection, Q_ARG(int, index)),
           "could not activate a workspace filter");
}

void verifyTree(const InstalledHost& host)
{
    auto* root = group(host, rootId);
    auto* child = group(host, childId);
    auto* nested = group(host, nestedId);
    auto* prefix = group(host, prefixId);
    auto* noRoot = group(host, noRootId);
    auto* ungrouped = group(host, {});
    verify(root && child && nested && prefix && noRoot && ungrouped, "tree lost a registered or ungrouped workspace");
    verify(!root->parent() && child->parent() == root && nested->parent() == child &&
           !prefix->parent() && !noRoot->parent() && !ungrouped->parent(),
           "tree did not respect immediate registered ancestors or path component boundaries");
    verify(nested->indexOfChild(session(host, QStringLiteral("nested-note"))) >= 0 &&
           ungrouped->indexOfChild(session(host, QStringLiteral("ungrouped-note"))) >= 0,
           "tree changed a session's workspace identity");
    const int pinIndex = root->indexOfChild(session(host, QStringLiteral("older-pin")));
    const int ordinaryIndex = root->indexOfChild(session(host, QStringLiteral("ordinary-root")));
    verify(pinIndex >= 0 && ordinaryIndex > pinIndex, "grouped catalog lost the order of pinned and ordinary sessions");
}

void organize(const InstalledHost& host)
{
    verify(control<QComboBox>(host, "loomAiSessionCatalogMode")->currentData() == QStringLiteral("flat"),
           "an existing history without a saved layout must open flat");
    until([&] { return catalog(host)->topLevelItemCount() == 7; }, "flat list did not show all active sessions");
    verify(!group(host, rootId) && !session(host, QStringLiteral("archived-note")), "flat layout contained unexpected group or archived rows");
    auto* ordinary = session(host, QStringLiteral("ordinary-root"));
    verify(ordinary, "flat list lost the source session");
    catalog(host)->setCurrentItem(ordinary);
    until([&] { return answersWith(host, rootAnswer) == 1; }, "flat selection did not open its history");

    selectMode(host, QStringLiteral("workspace"));
    until([&] { return group(host, rootId) && group(host, nestedId); }, "workspace grouping did not render");
    verify(!group(host, childId)->parent() && !group(host, nestedId)->parent() && answersWith(host, rootAnswer) == 1,
           "workspace grouping must keep flat group boundaries and preserve the transcript");
    selectMode(host, QStringLiteral("tree"));
    until([&] { return group(host, nestedId) && group(host, nestedId)->parent(); }, "tree grouping did not render");
    verifyTree(host);

    auto* archived = control<QCheckBox>(host, "loomAiCatalogArchived");
    archived->click();
    until([&] { return session(host, QStringLiteral("archived-note")) && !session(host, QStringLiteral("nested-note")); },
          "tree did not use the archived history scope");
    archived->click();
    until([&] { return session(host, QStringLiteral("nested-note")) && !session(host, QStringLiteral("archived-note")); },
          "tree did not restore the active scope");

    group(host, rootId)->setExpanded(false);
    auto* filter = control<QLineEdit>(host, "loomAiCatalogSearch");
    filter->setText(QStringLiteral("Nested catalog note"));
    until([&] { return session(host, QStringLiteral("nested-note")) && !session(host, QStringLiteral("ordinary-root")); },
          "title search did not return the nested session");
    verify(QMetaObject::invokeMethod(filter, "returnPressed"), "could not open the result of a title search");
    until([&] {
        auto* nested = session(host, QStringLiteral("nested-note"));
        return nested && catalog(host)->currentItem() == nested && catalog(host)->visualItemRect(nested).isValid() &&
            answersWith(host, nestedAnswer) == 1;
    }, "title search did not open and reveal a session inside collapsed groups");
    filter->clear();
    until([&] { return session(host, QStringLiteral("ordinary-root")) && group(host, nestedId); },
          "clearing the title search did not restore the full catalog");

    group(host, nestedId)->setExpanded(false);
    group(host, childId)->setExpanded(false);
    group(host, rootId)->setExpanded(false);
    selectMode(host, QStringLiteral("flat"));
    until([&] { return catalog(host)->topLevelItemCount() == 7 && !group(host, rootId); }, "returning to flat did not remove group rows");
    selectMode(host, QStringLiteral("tree"));
    until([&] { return group(host, rootId) && !group(host, rootId)->isExpanded(); },
          "switching views changed stored expansion preferences");
}

void revealSearchResult(InstalledHost& host)
{
    verify(control<QComboBox>(host, "loomAiSessionCatalogMode")->currentData() == QStringLiteral("tree"),
           "cold history did not restore tree grouping");
    until([&] { return group(host, nestedId); }, "cold tree did not load workspace descendants");
    verifyTree(host);
    verify(!group(host, rootId)->isExpanded() && !group(host, childId)->isExpanded() && !group(host, nestedId)->isExpanded(),
           "cold history did not restore collapsed ancestors");

    auto* filter = control<QLineEdit>(host, "loomAiCatalogSearch");
    filter->setText(QStringLiteral("Root ordinary"));
    until([&] { return !session(host, QStringLiteral("nested-note")); }, "title filter did not hide the future message hit");
    control<QPushButton>(host, "loomAiHistorySearch")->click();
    control<QLineEdit>(host, "loomAiHistoryQuery")->setText(nestedAnswer);
    auto* hits = control<QListWidget>(host, "loomAiHistoryHits");
    until([&] {
        return hits->count() == 1 && hits->item(0)->data(Qt::UserRole + 1) == QStringLiteral("nested-note-run");
    }, "cross-session content search missed the nested answer");
    auto* hit = hits->item(0);
    verify(QMetaObject::invokeMethod(hits, "itemActivated", Q_ARG(QListWidgetItem*, hit)), "could not select the message hit");
    until([&] {
        auto* nested = session(host, QStringLiteral("nested-note"));
        const auto* root = group(host, rootId);
        const auto* child = group(host, childId);
        const auto* leaf = group(host, nestedId);
        return nested && root && child && leaf && catalog(host)->currentItem() == nested &&
            catalog(host)->visualItemRect(nested).isValid() && root->isExpanded() && child->isExpanded() &&
            leaf->isExpanded() && answersWith(host, nestedAnswer) == 1 &&
            control<QComboBox>(host, "loomAiOutline")->currentData() == QStringLiteral("nested-note-run");
    }, "message hit did not expand the tree and reveal the original response");
    verify(filter->text().isEmpty(), "a conflicting title filter hid the selected session");
}

void moveSession(InstalledHost& host)
{
    until([&] { return group(host, nestedId); }, "cold tree did not restore before workspace actions");
    verify(group(host, rootId)->isExpanded() && group(host, childId)->isExpanded() && group(host, nestedId)->isExpanded(),
           "expanded ancestors from the selected search hit were not saved");
    selectWorkspace(host, childId);
    until([&] { return session(host, QStringLiteral("source-note")) && !session(host, QStringLiteral("nested-note")); },
          "a parent workspace filter included sessions from its descendant");
    selectWorkspace(host, {});
    const auto id = QStringLiteral("unbound-note");
    until([&] { return session(host, id) && group(host, prefixId); }, "switching back to all workspaces lost available sessions");
    auto* entry = session(host, id);
    catalog(host)->scrollToItem(entry);
    const auto rect = catalog(host)->visualItemRect(entry);
    verify(rect.isValid(), "unbound session row is not visible for its action menu");
    const auto position = rect.center();
    verify(QMetaObject::invokeMethod(catalog(host), "customContextMenuRequested", Qt::DirectConnection, Q_ARG(QPoint, position)),
           "could not open a session context menu from the tree");
    QAction* move = nullptr;
    for (auto* menu : host.chat()->findChildren<QMenu*>()) {
        if (menu->title() != QStringLiteral("移到工作区")) continue;
        for (auto* action : menu->actions())
            if (action->text() == QStringLiteral("Prefix sibling")) move = action;
    }
    verify(move && move->isEnabled(), "tree session row lost its move action");
    move->trigger();
    until([&] {
        auto* moved = session(host, id);
        return moved && moved->parent() == group(host, prefixId);
    }, "moving the session did not update its tree membership");
}
}

void exerciseInstalledSessionCatalog(InstalledHost& host, const QString& phase)
{
    until([&] { return control<QPlainTextEdit>(host, "loomAiPrompt")->isEnabled(); }, "installed catalog history did not open");
    if (phase == "session-catalog-init") return;
    if (phase == "session-catalog-organize") return organize(host);
    if (phase == "session-catalog-reopen") return revealSearchResult(host);
    verify(phase == "session-catalog-move", "unexpected session catalog phase");
    moveSession(host);
}
