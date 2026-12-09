#include "installed_workspace_query.hpp"
#include "installed_chat.hpp"
#include "installed_files.hpp"
#include <loom_ai/workspace_query.hpp>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QTextBlock>
#include <iostream>

namespace {
const auto workspace = QStringLiteral("Pattern notebook");
const auto module = QStringLiteral("org.loom.ai.tool.files");
const auto panel = QStringLiteral("chosen/src/deep/panel.tsx");
const auto original = QStringLiteral("LegacyNeedle\n\n前置😀 token27 end\nDocument73\n").toUtf8();
const auto replacement = QStringLiteral("LegacyNeedle\n\n前置😀 token61 end\nDocument73\n").toUtf8();

void writeFile(const QDir& root, const QString& path, const QByteArray& content)
{
    QSaveFile file(root.filePath(path));
    verify(file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.commit(),
           "Could not write isolated pattern fixture");
}

void fixture(const QDir& root)
{
    verify(root.mkpath("chosen/src/deep") && root.mkpath("other/src/deep") && root.mkpath("chosen/src/.git"),
           "Could not create isolated pattern directories");
    writeFile(root, panel, original);
    writeFile(root, "chosen/src/deep/.hidden.tsx", "token87\n");
    writeFile(root, "chosen/src/deep/ignored.tsx", "token91\n");
    writeFile(root, "chosen/src/deep/notes.md", "Document92\n");
    writeFile(root, "chosen/src/.git/metadata.tsx", "not workspace source\n");
    writeFile(root, "chosen/.ignore", "ignored.tsx\n");
    writeFile(root, "other/src/deep/panel.tsx", "token99\n");
}

void mode(InstalledHost& host, const char* type)
{
    auto* selector = control<QComboBox>(host, "loomAiFileSearchMode");
    until([&] { return selector->isVisible() && selector->findData(type) >= 0; }, "Pattern query mode unavailable");
    selector->setCurrentIndex(selector->findData(type));
}

QListWidget* query(InstalledHost& host, const QString& pattern, int expected)
{
    auto* command = control<QLineEdit>(host, "loomAiFileSearchQuery");
    auto* run = control<QPushButton>(host, "loomAiRunFileSearch");
    auto* hits = control<QListWidget>(host, "loomAiFileSearchHits");
    command->setText(pattern);
    until([&] { return run->isEnabled(); }, "Pattern query command disabled");
    run->click();
    until([&] { return hits->isVisible() && hits->count() == expected; }, "Pattern returned the wrong set of hits");
    return hits;
}

void open(InstalledHost& host, QListWidget* list, const QString& path)
{
    int row = 0;
    for (; row < list->count(); ++row)
        if (list->item(row)->text().contains(path)) break;
    verify(row < list->count(), "Expected query result is missing");
    list->setCurrentRow(row);
    control<QPushButton>(host, "loomAiOpenFileHit")->click();
}

void selectDirectory(InstalledHost& host)
{
    selectInstalledWorkspace(host, workspace);
    openInstalledFilePanel(host);
    selectInstalledFile(host, "chosen");
    auto* scope = control<QComboBox>(host, "loomAiFileSearchScope");
    until([&] { return scope->itemText(1).contains("chosen"); }, "Selected path scope not displayed");
    scope->setCurrentIndex(1);
}

void expectSelection(InstalledHost& host, const QString& text, int line, int column)
{
    auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
    until([&] {
        const auto cursor = preview->textCursor();
        return cursor.blockNumber() + 1 == line && cursor.selectedText() == text &&
               cursor.selectionStart() - cursor.block().position() == column;
    }, "File preview did not restore the original match range");
}
}

void exerciseInstalledWorkspaceQuery(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    using namespace loom_ai::ports;
    const QDir root(QDir(trial).filePath("records"));
    const QDir artifacts(evidence);
    auto* preview = control<QPlainTextEdit>(host, "loomAiFilePreview");
    if (phase == "workspace-query-upgrade") {
        fixture(root);
        createInstalledWorkspace(host, workspace);
        openInstalledFilePanel(host);
        chooseInstalledWorkspaceRoot(host, root.path());
        selectDirectory(host);
        const auto* selector = control<QComboBox>(host, "loomAiFileSearchMode");
        verify(!host.published<WorkspaceQueryPort>(workspaceQueryKey) && selector->isHidden(),
               "Legacy Files exposed an unavailable pattern method");
        auto* hits = query(host, "LegacyNeedle", 1);
        open(host, hits, panel);
        expectSelection(host, "LegacyNeedle", 1, 0);
        const auto prior = host.installed(module);
        const auto upgraded = host.install(qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), module);
        verify(prior.packageHash != upgraded && host.installed(module).pending, "Files update was not staged in the existing workspace");
        return;
    }

    verify(!host.installed(module).pending, "Files update persisted as pending after restart");
    until([&] { return host.published<WorkspaceQueryPort>(workspaceQueryKey); }, "Updated Files did not publish pattern queries");
    std::cout << module.toStdString() << ' ' << host.installed(module).packageHash.toStdString() << '\n';
    selectDirectory(host);
    if (phase == "workspace-query-reopen") {
        mode(host, "regex");
        open(host, query(host, "token[0-9]+", 1), panel);
        expectSelection(host, "token61", 3, 5);
        host.capture(artifacts.filePath("workspace-pattern-reopen.png"));
        return;
    }

    mode(host, "glob");
    auto* hits = query(host, "src/**/*.{ts,tsx}", 3);
    verify(hits->findItems(".hidden.tsx", Qt::MatchContains).size() == 1 &&
           hits->findItems("ignored.tsx", Qt::MatchContains).size() == 1 &&
           hits->findItems("metadata.tsx", Qt::MatchContains).isEmpty() &&
           hits->findItems("other/", Qt::MatchContains).isEmpty(), "Glob applied the wrong hidden, ignore, or directory rules");
    host.capture(artifacts.filePath("workspace-pattern-glob.png"));
    open(host, hits, panel);
    until([&] { return preview->toPlainText().contains("LegacyNeedle"); }, "Path result did not open a file preview");

    mode(host, "regex");
    auto* include = control<QLineEdit>(host, "loomAiFileSearchInclude");
    verify(include->isVisible(), "Regex include input was unavailable");
    include->setText("*.{ts,tsx}");
    open(host, query(host, "^Document[0-9]+$", 1), panel);
    expectSelection(host, "Document73", 4, 0);
    include->clear();
    open(host, query(host, "^$", 1), panel);
    expectSelection(host, {}, 2, 0);

    hits = query(host, "token[0-9]+", 1);
    open(host, hits, panel);
    expectSelection(host, "token27", 3, 5);
    host.capture(artifacts.filePath("workspace-pattern-regex.png"));
    writeFile(root, panel, replacement);
    open(host, hits, panel);
    auto* status = control<QLabel>(host, "loomAiFileStatus");
    until([&] { return preview->toPlainText().isEmpty() && status->text().contains(QStringLiteral("重新搜索")); },
          "Stale regex match opened replacement bytes");
    verify(!control<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled(), "A stale regex result exposed an attachment");
    host.capture(artifacts.filePath("workspace-pattern-stale.png"));
}
