#include "installed_indexed_history.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>

namespace {
const auto term = QStringLiteral("cedarforest");
const auto strong = QStringLiteral("ranked-answer");
const auto recent = QStringLiteral("recent-first-run");
const auto overviewMarker = QStringLiteral("Blue fixture answer");

void openSearch(const InstalledHost& host, bool enabled)
{
    control<QPushButton>(host, "loomAiHistorySearch")->click();
    auto* option = control<QCheckBox>(host, "loomAiIndexedHistorySearch");
    verify(option->isVisible() && option->isEnabled() && option->isChecked() == enabled,
        "installed dialog did not restore the current full-text preference");
}

void closeSearch(const InstalledHost& host)
{
    control<QDialog>(host, "loomAiHistorySearchDialog")->reject();
}

QListWidgetItem* expectHit(const InstalledHost& host, int count, const QString& run, bool answer, bool ranked)
{
    auto* list = control<QListWidget>(host, "loomAiHistoryHits");
    auto* status = control<QLabel>(host, "loomAiHistorySearchStatus");
    until([&] {
        return list->count() == count && list->item(0)->data(Qt::UserRole + 1).toString() == run &&
            status->text().contains(QStringLiteral("按相关度")) == ranked;
    }, "the search did not produce the expected scope, order and mode");
    auto* hit = list->item(0);
    verify(hit->data(Qt::UserRole + 2).toBool() == answer, "the hit did not identify question versus answer");
    return hit;
}

void setQuery(const InstalledHost& host, const QString& query)
{
    control<QLineEdit>(host, "loomAiHistoryQuery")->setText(query);
}

void selectWorkspace(const InstalledHost& host, const QString& workspace, int expectedSessions)
{
    auto* picker = control<QComboBox>(host, "loomAiWorkspace");
    const int index = picker->findData(workspace);
    verify(index >= 2 && QMetaObject::invokeMethod(picker, "activated", Qt::DirectConnection, Q_ARG(int, index)),
        "the installed catalog did not activate the fixture workspace");
    until([&] {
        return picker->currentData().toString() == workspace &&
            control<QTreeWidget>(host, "loomAiSessions")->topLevelItemCount() == expectedSessions;
    }, "the catalog did not settle the selected workspace");
}

void searchCurrentHistory(InstalledHost& host)
{
    selectWorkspace(host, QStringLiteral("index-alpha"), 2);
    openSearch(host, false);
    setQuery(host, term);
    expectHit(host, 2, recent, false, false);

    auto* option = control<QCheckBox>(host, "loomAiIndexedHistorySearch");
    option->click();
    expectHit(host, 2, strong, true, true);
    setQuery(host, QStringLiteral("蓝色"));
    expectHit(host, 1, strong, true, false);
    verify(control<QLabel>(host, "loomAiHistorySearchStatus")->text().contains(QStringLiteral("字面匹配")),
        "the two-character Chinese query did not disclose literal fallback");
    setQuery(host, QStringLiteral("%_?"));
    expectHit(host, 1, strong, true, true);
    setQuery(host, QStringLiteral("hiddenfixture"));
    until([&] {
        return control<QListWidget>(host, "loomAiHistoryHits")->count() == 0 &&
            control<QLabel>(host, "loomAiHistorySearchStatus")->text().contains(QStringLiteral("没有匹配"));
    }, "indexed search exposed material, failed answer or tool-event text");

    setQuery(host, term);
    auto* hit = expectHit(host, 2, strong, true, true);
    auto* hits = control<QListWidget>(host, "loomAiHistoryHits");
    verify(QMetaObject::invokeMethod(hits, "itemActivated", Q_ARG(QListWidgetItem*, hit)),
        "could not open the indexed answer hit");
    until([&] {
        return answersWith(host, overviewMarker) == 1 &&
            control<QComboBox>(host, "loomAiOutline")->currentData().toString() == strong;
    }, "indexed hit selection did not reveal the original answer");

    selectWorkspace(host, QStringLiteral("index-beta"), 1);
    openSearch(host, true);
    setQuery(host, term);
    expectHit(host, 1, QStringLiteral("other-workspace-run"), true, true);
    closeSearch(host);

    selectWorkspace(host, QStringLiteral("index-alpha"), 2);
    auto* archived = control<QCheckBox>(host, "loomAiCatalogArchived");
    archived->click();
    until([&] { return control<QTreeWidget>(host, "loomAiSessions")->topLevelItemCount() == 1; },
        "archive scope did not isolate the archived fixture");
    openSearch(host, true);
    setQuery(host, term);
    expectHit(host, 1, QStringLiteral("archived-run"), true, true);
    closeSearch(host);
    archived->click();
}
}

void exerciseInstalledIndexedHistory(InstalledHost& host, const QString& phase)
{
    until([&] { return control<QPlainTextEdit>(host, "loomAiPrompt")->isEnabled(); },
        "the installed history was not ready");
    if (phase == "indexed-history-init") return;
    if (phase == "indexed-history-search") return searchCurrentHistory(host);

    verify(phase == "indexed-history-reopen" || phase == "indexed-history-disabled", "unexpected indexed history phase");
    const bool enabled = phase == "indexed-history-reopen";
    auto* workspace = control<QComboBox>(host, "loomAiWorkspace");
    verify(workspace->currentData().toString() == QStringLiteral("index-alpha"), "cold history lost its selected workspace");
    openSearch(host, enabled);
    setQuery(host, term);
    if (enabled) {
        expectHit(host, 2, strong, true, true);
        control<QCheckBox>(host, "loomAiIndexedHistorySearch")->click();
    }
    expectHit(host, 2, recent, false, false);
    closeSearch(host);
}
