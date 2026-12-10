#include "installed_session_order.hpp"
#include "installed_chat.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
constexpr int workspaceRole = Qt::UserRole + 5;
const auto alpha = QStringLiteral("order-alpha");
const auto oldSession = QStringLiteral("order-old");
const auto newSession = QStringLiteral("order-new");
const auto pin = QStringLiteral("order-pin");
const auto recentBeta = QStringLiteral("order-beta-recent");
const auto earlyBeta = QStringLiteral("order-beta-early");
const auto filler = QStringLiteral("order-filler");
const auto retry = QStringLiteral("order-retry");
const auto forked = QStringLiteral("order-fork");
const auto olderArchive = QStringLiteral("order-archive-old");
const auto newerArchive = QStringLiteral("order-archive-new");

const QStringList recentFlat{pin, recentBeta, oldSession, filler, newSession, earlyBeta, retry, forked};
const QStringList manualFlat{pin, recentBeta, newSession, filler, oldSession, earlyBeta, retry, forked};
const QStringList recentAlpha{pin, oldSession, filler, newSession, retry, forked};
const QStringList manualAlpha{pin, oldSession, newSession, filler, retry, forked};

void select(const InstalledHost& host, const char* name, const QString& value)
{
    auto* picker = control<QComboBox>(host, name);
    const int index = picker->findData(value);
    verify(index >= 0 && picker->isEnabled(), "session ordering option is unavailable");
    picker->setCurrentIndex(index);
    verify(QMetaObject::invokeMethod(picker, "activated", Qt::DirectConnection, Q_ARG(int, index)),
           "could not activate the catalog option");
}

QTreeWidget* tree(const InstalledHost& host)
{
    return control<QTreeWidget>(host, "loomAiSessions");
}

QTreeWidgetItem* findRow(const InstalledHost& host, int role, const QString& id)
{
    for (QTreeWidgetItemIterator it(tree(host)); *it; ++it) {
        const auto data = (*it)->data(0, role);
        if (data.isValid() && data.toString() == id) return *it;
    }
    return nullptr;
}

QStringList rows(const InstalledHost& host, const QString& workspace = {})
{
    const auto* list = tree(host);
    const auto* group = workspace.isEmpty() ? list->invisibleRootItem() : findRow(host, workspaceRole, workspace);
    QStringList ids;
    if (!group) return ids;
    for (int index = 0; index < group->childCount(); ++index) {
        const auto id = group->child(index)->data(0, Qt::UserRole).toString();
        if (!id.isEmpty()) ids.push_back(id);
    }
    return ids;
}

void expectOrder(const InstalledHost& host, const QStringList& expected, const char* reason,
                 const QString& workspace = {})
{
    until([&] { return rows(host, workspace) == expected; }, reason);
}

void expectMode(const InstalledHost& host, const QString& expected)
{
    until([&] { return control<QComboBox>(host, "loomAiSessionOrderMode")->currentData().toString() == expected; },
          "the catalog did not enter the expected ordering mode");
}

void moveRowUp(const InstalledHost& host, const QString& id, bool enabled = true)
{
    auto* row = findRow(host, Qt::UserRole, id);
    verify(row && !row->isHidden(), "the intended session row is unavailable");
    auto* list = tree(host);
    list->scrollToItem(row);
    const auto rect = list->visualItemRect(row);
    verify(rect.isValid(), "the intended session row is outside the visible tree");
    const auto point = rect.center();
    verify(QMetaObject::invokeMethod(list, "customContextMenuRequested", Qt::DirectConnection, Q_ARG(QPoint, point)),
           "could not open the session row's action menu");
    for (auto* menu : host.chat()->findChildren<QMenu*>()) {
        auto* action = menu->findChild<QAction*>("loomAiMoveSessionUp");
        if (!menu->isVisible() || !action) continue;
        verify(action->isEnabled() == enabled, "a row action crossed the visible group or pin boundary");
        const QPointer<QMenu> opened(menu);
        if (enabled) action->trigger();
        if (opened) opened->close();
        return;
    }
    verify(false, "the session row lost its move-up action");
}

void arrange(const InstalledHost& host)
{
    expectMode(host, QStringLiteral("recent"));
    expectOrder(host, recentFlat, "recent order did not use actual questions within each pin partition");

    auto* search = control<QLineEdit>(host, "loomAiCatalogSearch");
    search->setText(QStringLiteral("Switchable"));
    expectOrder(host, {oldSession, newSession}, "title filter did not restrict the flat catalog");
    moveRowUp(host, newSession);
    expectMode(host, QStringLiteral("manual"));
    expectOrder(host, {newSession, oldSession}, "a valid reorder did not put the requested row first");
    search->clear();
    expectOrder(host, manualFlat, "filtered reordering displaced hidden entries in the flat sequence");

    select(host, "loomAiWorkspace", alpha);
    expectOrder(host, {pin, newSession, filler, oldSession, retry, forked},
                "workspace filtering changed the manual sequence");
    auto* workspace = control<QComboBox>(host, "loomAiWorkspace");
    workspace->setCurrentIndex(0);
    verify(QMetaObject::invokeMethod(workspace, "activated", Qt::DirectConnection, Q_ARG(int, 0)),
           "could not restore the all-workspaces filter");
    expectOrder(host, manualFlat, "workspace filtering lost the full flat sequence");

    select(host, "loomAiSessionCatalogMode", QStringLiteral("workspace"));
    expectOrder(host, recentAlpha, "grouped mode inherited the flat manual changes", alpha);
    moveRowUp(host, oldSession, false);
    moveRowUp(host, newSession);
    expectOrder(host, manualAlpha, "same-group row operation did not update the workspace order", alpha);

    select(host, "loomAiSessionCatalogMode", QStringLiteral("flat"));
    expectOrder(host, manualFlat, "grouped reordering changed the full flat order");
    auto* archived = control<QCheckBox>(host, "loomAiCatalogArchived");
    archived->click();
    expectOrder(host, {newerArchive, olderArchive}, "manual active reordering changed hidden archive positions");
    moveRowUp(host, olderArchive);
    expectOrder(host, {olderArchive, newerArchive}, "archived ordering did not use the original session IDs");
    archived->click();
    expectOrder(host, manualFlat, "archived reordering changed the active sequence");

    select(host, "loomAiSessionCatalogMode", QStringLiteral("tree"));
    expectOrder(host, manualAlpha, "workspace tree did not share the grouped manual sequence", alpha);
}

void reopenAndReset(const InstalledHost& host)
{
    expectMode(host, QStringLiteral("manual"));
    verify(control<QComboBox>(host, "loomAiSessionCatalogMode")->currentData() == QStringLiteral("tree"),
           "cold history did not restore its grouped layout");
    expectOrder(host, manualAlpha, "cold history lost grouped ordering", alpha);
    select(host, "loomAiSessionCatalogMode", QStringLiteral("flat"));
    expectOrder(host, manualFlat, "cold history lost flat ordering");

    auto* archived = control<QCheckBox>(host, "loomAiCatalogArchived");
    archived->click();
    expectOrder(host, {olderArchive, newerArchive}, "cold history lost the archived sequence");
    select(host, "loomAiSessionOrderMode", QStringLiteral("recent"));
    expectOrder(host, {newerArchive, olderArchive}, "returning to recent did not reset the archived sequence");
    archived->click();
    expectOrder(host, recentFlat, "returning to recent did not restore the full order");

    select(host, "loomAiSessionOrderMode", QStringLiteral("manual"));
    expectOrder(host, recentFlat, "starting manual mode again restored an old flat preference");
    select(host, "loomAiSessionCatalogMode", QStringLiteral("workspace"));
    expectOrder(host, recentAlpha, "starting manual mode again restored an old grouped preference", alpha);
    select(host, "loomAiSessionOrderMode", QStringLiteral("recent"));
    select(host, "loomAiSessionCatalogMode", QStringLiteral("flat"));
    expectOrder(host, recentFlat, "reset did not leave the expected flat order before exit");
}
}

void exerciseInstalledSessionOrder(InstalledHost& host, const QString& phase)
{
    until([&] { return control<QPlainTextEdit>(host, "loomAiPrompt")->isEnabled(); },
          "installed session order history did not open");
    if (phase == "session-order-init") return;
    if (phase == "session-order-arrange") return arrange(host);
    if (phase == "session-order-reopen") return reopenAndReset(host);
    verify(phase == "session-order-reset", "unexpected session order phase");
    expectMode(host, QStringLiteral("recent"));
    expectOrder(host, recentFlat, "cold history did not preserve the return to recent ordering");
}
