/** @file file_panel_cases.cpp
 * @brief 用真实 Files 面板核对本地预览、审批、工作区历史与跨进程换包。
 */
#include "file_panel_cases.hpp"
#include "../installed_host.hpp"
#include "p2_cases.hpp"

#include <loom_ai/session.hpp>
#include <loom_ai/workspace_browser.hpp>
#include <QFileInfo>
#include <QVersionNumber>
#include <windows.h>
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPdfWriter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTreeWidget>
#include <iostream>

namespace {
using namespace loom_ai::ports;

const QString files = "org.loom.ai.tool.files";
const QString packageName = "loom_ai_tool_files.pluginpkg";

/** @brief 使用 Qt 元对象所在模块核实面板只有一个，且由 Files 提供。 */
void verifyProvider(InstalledHost& host)
{
    until([&] { return host.published<WorkspaceBrowserPort>(workspaceBrowserKey) &&
        host.chat() && host.chat()->findChild<QWidget*>("loomAiFilePanel"); }, "missing browser provider");
    const auto panels = host.chat()->findChildren<QWidget*>("loomAiFilePanel");
    verify(panels.size() == 1, "workspace has duplicate Files panels");
    HMODULE module = nullptr;
    verify(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(panels.first()->metaObject()), &module) != 0, "cannot identify the browser DLL");
    wchar_t path[32768];
    const auto count = GetModuleFileNameW(module, path, DWORD(std::size(path)));
    verify(count && count < std::size(path) &&
        QFileInfo(QString::fromWCharArray(path, int(count))).fileName() == "loom_ai_tool_files.dll", "wrong browser DLL");
}

/** @brief 等待旧界面及入口撤下，未挂载期间普通问答仍可用。 */
void verifyWithdrawal(InstalledHost& host, const QPointer<QWidget>& previous)
{
    until([&] {
        if (!host.chat() || previous || host.published<WorkspaceBrowserPort>(workspaceBrowserKey)) return false;
        auto* toggle = host.chat()->findChild<QAbstractButton*>("LoomAiFiles");
        auto* composer = host.chat()->findChild<QPlainTextEdit*>("LoomAiComposer");
        return (!toggle || !toggle->isVisible()) && composer && composer->isEnabled();
    }, "Files withdrawal left a stale panel or disabled direct chat");
}

/** @brief 连续撤回并重新发布开始页，随后由真实请求与审批计数检查重复连接。 */
void remount(InstalledHost& host)
{
    for (int i = 0; i < 200; ++i) {
        const QPointer<QWidget> oldPage = host.chat();
        host.setEnabled("org.loom.ai.ui", false);
        until([&] { return !oldPage && !host.chat(); }, "retired conversation retained");
        host.setEnabled("org.loom.ai.ui", true);
        host.showChat();
        verifyProvider(host);
        verify(host.chat()->findChildren<QPlainTextEdit*>("LoomAiComposer").size() == 1,
               "remount duplicated the composer");
    }
    std::cout << "200 complete UI retirements and remounts." << std::endl;
}

/** @brief 先改变已审阅副本，证明失败时保留原包，再从独立构建的候选包安排重开。 */
void stageUpdate(InstalledHost& host, const QDir& workspace)
{
    const auto current = host.installed(files);
    const auto candidate = workspace.filePath(packageName);
    const auto changed = workspace.filePath("changed.pluginpkg");
    verify(QFile::copy(candidate, changed), "cannot create negative package copy");
    const auto stale = settled(host.previewPackage(changed));
    QFile file(changed);
    verify(file.open(QIODevice::Append) && file.write("!") == 1, "cannot simulate a changed archive");
    file.close();
    const auto failed = host.installReviewed(stale);
    until([&] { return failed.isReady(); }, "changed package did not settle");
    verify(!failed.tryResult()->hasValue() && !host.installed(files).pending &&
        host.installed(files).packageHash == current.packageHash && host.activeModuleVersion(files) == current.version,
        "failed Files review changed installed or running version");
    verifyProvider(host);
    const auto digest = host.install(candidate, files);
    const auto staged = host.installed(files);
    verify(staged.pending && staged.packageHash == digest && digest != current.packageHash &&
        QVersionNumber::fromString(staged.version) > QVersionNumber::fromString(current.version) &&
        host.activeModuleVersion(files) == current.version, "Files upgrade did not require a fresh process");
    std::cout << "Files " << current.version.toStdString() << " -> " << staged.version.toStdString()
              << " verified failed review and pending upgrade." << std::endl;
}

const QString first = "What is nine squared? Answer with digits only.";
const QString followup = "What is thirteen plus thirteen? Answer with digits only.";
const QString question = "Reply with only the verification number from the selected file.";
const QString north = "north/entry.md";
const QString markdown = "# MEDIA_PRIVATE_MARKDOWN\n\n**Bold proof**\n\n![Local image](swatches.png)\n";
const QColor red(224, 33, 42), blue(26, 78, 223), green(30, 178, 72), yellow(246, 202, 25);

void writePdf(const QString& path, const QColor& one, const QColor& two)
{
    QSaveFile file(path);
    verify(file.open(QIODevice::WriteOnly), "cannot create synthetic PDF");
    {
        QPdfWriter pdf(&file);
        pdf.setResolution(72);
        verify(pdf.setPageSize(QPageSize(QSizeF(180, 120), QPageSize::Point)) &&
               pdf.setPageMargins(QMarginsF(), QPageLayout::Point), "cannot set PDF geometry");
        QPainter painter(&pdf);
        verify(painter.isActive(), "cannot paint synthetic PDF");
        painter.fillRect(painter.viewport(), one);
        verify(pdf.newPage(), "cannot add a PDF page");
        painter.fillRect(painter.viewport(), two);
    }
    verify(file.commit(), "cannot publish synthetic PDF");
}

void writeMedia(const QDir& directory)
{
    QImage swatches(120, 80, QImage::Format_RGB32);
    swatches.fill(red);
    QPainter painter(&swatches);
    painter.fillRect(60, 0, 60, 80, blue);
    painter.end();
    verify(swatches.save(directory.filePath("swatches.png")), "cannot write PNG fixture");
    writePdf(directory.filePath("document.pdf"), red, blue);
    QFile notes(directory.filePath("notes.md"));
    const auto source = markdown.toUtf8();
    verify(notes.open(QIODevice::WriteOnly | QIODevice::NewOnly) && notes.write(source) == source.size(),
           "cannot write Markdown fixture");
}

bool matches(const QColor& actual, const QColor& target)
{
    return qAbs(actual.red() - target.red()) < 12 && qAbs(actual.green() - target.green()) < 12 &&
           qAbs(actual.blue() - target.blue()) < 12 && actual.alpha() == 255;
}

class PanelCase {
public:
    PanelCase(InstalledHost& app, QDir directory)
        : host(app), work(directory), records(work.filePath("records")), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& port) {
            listener = port.subscribe([this](const auto& value) { state = value; });
        }));
        verify(listener && records.exists(), "missing file panel test workspace");
    }

    void run(const QString& model, const QString& endpoint)
    {
        click("LoomAiModel");
        widget<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        widget<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !host.chat()->findChild<QDialog*>("LoomAiModelSettings"); }, "model settings remained open");
        writeMedia(records);
        command(SessionAction::CreateWorkspace, {}, "Local previews");
        const auto space = state.selectedWorkspaceId;
        command(SessionAction::SetWorkspaceRoot, space, records.canonicalPath());
        ask(first, "81", 0);
        click("LoomAiFiles");
        verifyMedia();
        verifyMarkdown();
        click("LoomAiFiles");
        verify(state.turns.size() == 1 && state.historyApproval.isEmpty() &&
               widget<QPlainTextEdit>("LoomAiComposer")->toPlainText().isEmpty() &&
               !widget<QAbstractButton>("LoomAiRemoveAttachment")->isVisible(), "preview populated a draft or attachment");
        ask(followup, "26", 1);
        command(SessionAction::Select, {}, space);
        click("LoomAiFiles");
        verifySearch();
        click("loomAiAttachWorkspaceFile");
        if (widget<QWidget>("loomAiFilePanel")->isVisible()) click("LoomAiFiles");
        auto* composer = widget<QPlainTextEdit>("LoomAiComposer");
        composer->setPlainText(question);
        click("LoomAiSend");
        const auto message = widget<QLabel>("LoomAiConfirmMessage")->text();
        verify(message.contains(north) && message.contains(model) && message.contains(endpoint),
               "approval did not identify the selected file and model");
        click("LoomAiReject");
        until([&] { return !host.chat()->findChild<QDialog*>("LoomAiApproveAttachment"); },
              "declined attachment review remained open");
        verify(!state.busy && state.turns.isEmpty() && composer->toPlainText() == question,
               "declined file send changed the draft or started a run");
        click("LoomAiSend");
        verify(widget<QDialog>("LoomAiApproveAttachment")->isVisible(), "missing fresh upload consent");
        verify(host.chat()->findChildren<QDialog*>("LoomAiApproveAttachment").size() == 1, "duplicate approval");
        permit(2);
        click("LoomAiApprove");
        answer(1, "84627019");
        verify(state.turns.first().materialName == "entry.md", "wrong basename in the saved turn");
        std::cout << "Revalidated a stale file hit, then sent only its approved revision.\n" << std::flush;
    }

    void reopen()
    {
        const auto catalog = state.sessions;
        verify(catalog.size() == 2, "wrong number of file panel conversations after restart");
        for (const auto& session : catalog) {
            command(SessionAction::Select, session.id);
            if (state.turns.size() == 1) {
                verify(state.turns.first().prompt == question && state.turns.first().materialName == "entry.md" &&
                       state.turns.first().answer.contains("84627019"), "lost the approved revision");
                continue;
            }
            verify(state.turns.size() == 2 && state.turns.first().answer.trimmed() == "81" &&
                   state.turns.last().answer.trimmed() == "26", "preview changed prior answers");
            click("LoomAiFiles");
            verify(image().isNull() && widget<QPlainTextEdit>("loomAiFilePreview")->toPlainText().isEmpty(),
                   "local preview was restored without selecting a file");
            select("document.pdf");
            page(1, green);
            host.capture("start-panel-reopened.png");
            click("LoomAiFiles");
        }
    }

private:
    template<class T>
    T* widget(const char* id) const
    {
        auto* value = host.chat()->findChild<T*>(QString::fromLatin1(id));
        if (!value) throw std::runtime_error(id);
        return value;
    }

    void click(const char* id) const
    {
        auto* item = widget<QAbstractButton>(id);
        until([&] { return item->isVisible() && item->isEnabled(); }, id);
        item->click();
    }

    void command(SessionAction action, const QString& id, const QString& value = {})
    {
        settled(sessions.invoke([request = SessionCommand{action, id, value}](SessionPort& port) {
            return port.command(request);
        }));
    }

    void permit(int index) const
    {
        QFile gate(work.filePath(QString("permit-%1").arg(index)));
        verify(gate.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot signal the next approved request");
    }

    void answer(int count, const QString& expected) const
    {
        until([&] {
            auto* error = widget<QLabel>("LoomAiError");
            if (error->isVisible() && !error->text().isEmpty()) throw std::runtime_error(error->text().toStdString());
            if (state.busy || state.turns.size() < count) return false;
            const auto& turn = state.turns.last();
            if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
            verify(!turn.agent && !turn.cancelled && turn.answer.trimmed() == expected, "wrong answer in the file workspace");
            return true;
        }, "local model did not complete a direct answer", 80000);
    }

    void ask(const QString& prompt, const QString& expected, int index)
    {
        widget<QPlainTextEdit>("LoomAiComposer")->setPlainText(prompt);
        permit(index);
        click("LoomAiSend");
        answer(index + 1, expected);
    }

    void select(const QString& name)
    {
        auto* tree = widget<QTreeWidget>("loomAiFileTree");
        QTreeWidgetItem* entry = nullptr;
        until([&] {
            for (auto* item : tree->findItems(name, Qt::MatchExactly | Qt::MatchRecursive))
                if (item->data(0, Qt::UserRole).toString() == name) entry = item;
            return entry != nullptr;
        }, "synthetic file or directory is missing from the tree");
        tree->setCurrentItem(entry);
    }

    QImage image() const
    {
        auto* label = widget<QLabel>("loomAiMediaImage");
        return label->isVisible() ? label->pixmap(Qt::ReturnByValue).toImage() : QImage{};
    }

    void page(int number, const QColor& colour)
    {
        until([&] {
            const auto pixels = image();
            return !pixels.isNull() && matches(pixels.pixelColor(pixels.width() / 2, pixels.height() / 2), colour) &&
                   widget<QLabel>("loomAiMediaPage")->text() == QString("第 %1 / 2 页").arg(number);
        }, "wrong PDF raster or page number");
        verify(widget<QAbstractButton>("loomAiMediaPrevious")->isEnabled() == (number == 2) &&
               widget<QAbstractButton>("loomAiMediaNext")->isEnabled() == (number == 1) &&
               !widget<QAbstractButton>("loomAiAttachWorkspaceFile")->isEnabled(), "invalid PDF controls");
    }

    void verifyMedia()
    {
        select("swatches.png");
        until([&] {
            const auto pixels = image();
            return !pixels.isNull() && matches(pixels.pixelColor(pixels.width() / 4, pixels.height() / 2), red) &&
                   matches(pixels.pixelColor(3 * pixels.width() / 4, pixels.height() / 2), blue);
        }, "wrong PNG preview pixels");
        verify(!widget<QAbstractButton>("loomAiMediaPrevious")->isVisible() &&
               !widget<QAbstractButton>("loomAiAttachWorkspaceFile")->isEnabled() &&
               widget<QCheckBox>("loomAiMediaFit")->isChecked(), "invalid PNG controls");
        click("loomAiMediaFit");
        verify(image().size() == QSize(120, 80), "native-size preview scaled the image");
        host.capture("start-panel-png.png");
        click("loomAiMediaFit");
        select("document.pdf");
        page(1, red);
        click("loomAiMediaNext");
        page(2, blue);
        host.capture("start-panel-pdf.png");
        click("loomAiMediaPrevious");
        page(1, red);
        writePdf(records.filePath("document.pdf"), green, yellow);
        click("loomAiMediaNext");
        until([&] { return widget<QLabel>("loomAiFileStatus")->text().contains("请重新读取首页"); },
              "paging used a different PDF revision");
        verify(image().isNull() && !widget<QAbstractButton>("loomAiMediaNext")->isEnabled(), "stale PDF remained visible");
        click("loomAiMediaRefresh");
        page(1, green);
        click("loomAiMediaNext");
        page(2, yellow);
        std::cout << "Verified PNG size and pixels, PDF pages, rejected a stale page and reloaded the new PDF.\n" << std::flush;
    }

    void verifyMarkdown()
    {
        select("notes.md");
        auto* raw = widget<QPlainTextEdit>("loomAiFilePreview");
        until([&] { return raw->isVisible() && raw->toPlainText() == markdown; }, "wrong Markdown source");
        click("loomAiMarkdownFormatted");
        auto* formatted = widget<QTextBrowser>("loomAiMarkdownPreview");
        auto* doc = formatted->document();
        const auto linked = doc->resource(QTextDocument::ImageResource, QUrl("swatches.png")).value<QImage>();
        verify(formatted->isVisible() && !raw->isVisible() && !formatted->openLinks() && !formatted->openExternalLinks() &&
               doc->firstBlock().blockFormat().headingLevel() == 1 && formatted->toPlainText().contains("Bold proof") &&
               linked.size() == QSize(1, 1) && !linked.pixelColor(0, 0).alpha(), "Markdown loaded a linked image or lost formatting");
        host.capture("start-panel-markdown.png");
        click("loomAiMarkdownFormatted");
        verify(raw->isVisible() && raw->toPlainText() == markdown && !formatted->isVisible(), "format changed the Markdown source");
    }

    void verifySearch()
    {
        auto* query = widget<QLineEdit>("loomAiFileSearchQuery");
        auto* hits = widget<QListWidget>("loomAiFileSearchHits");
        auto* raw = widget<QPlainTextEdit>("loomAiFilePreview");
        auto* attach = widget<QAbstractButton>("loomAiAttachWorkspaceFile");
        const auto find = [&](int count) {
            click("loomAiRunFileSearch");
            until([&] { return hits->isVisible() && hits->count() == count; }, "wrong search result count");
        };
        const auto open = [&](int line, const QString& token) {
            const auto rows = hits->findItems(QString("%1 · 第 %2 行").arg(north).arg(line), Qt::MatchStartsWith);
            verify(rows.size() == 1, "wrong matching line");
            hits->setCurrentItem(rows.first());
            click("loomAiOpenFileHit");
            until([&] {
                return raw->textCursor().blockNumber() + 1 == line && raw->textCursor().selectedText() == "JuniperTrail" &&
                       raw->toPlainText().contains(token) && attach->isEnabled();
            }, "wrong highlighted search term or revision");
        };
        auto* mode = widget<QComboBox>("loomAiFileSearchMode");
        const auto selectMode = [&](const QString& value) {
            const int index = mode->findData(value);
            verify(mode->isVisible() && index >= 0, "missing search mode");
            mode->setCurrentIndex(index);
        };
        selectMode("glob");
        query->setText("**/entry.md");
        find(2);
        verify(hits->findItems(north, Qt::MatchExactly).size() == 1 &&
               hits->findItems("south/entry.md", Qt::MatchExactly).size() == 1, "wrong glob results");
        selectMode("regex");
        widget<QLineEdit>("loomAiFileSearchInclude")->setText("*.md");
        query->setText("^Juniper[A-Za-z]+");
        find(2);
        open(3, "OLD_PRIVATE_339");
        selectMode("literal");
        query->setText("junipertrail");
        find(2);
        verify(hits->findItems("south/entry.md · 第 2 行", Qt::MatchStartsWith).size() == 1, "missing neighbour");
        open(3, "OLD_PRIVATE_339");
        select("north");
        widget<QComboBox>("loomAiFileSearchScope")->setCurrentIndex(1);
        find(1);
        open(3, "OLD_PRIVATE_339");
        const auto path = records.filePath(north);
        verify(QFile::remove(path) && QFile::copy(work.filePath("revised.md"), path), "cannot replace the synthetic file");
        click("loomAiOpenFileHit");
        until([&] { return widget<QLabel>("loomAiFileStatus")->text().contains("请重新搜索"); },
              "stale search result was not rejected");
        verify(raw->toPlainText().isEmpty() && !attach->isEnabled(), "a stale file remained attachable");
        find(1);
        open(4, "84627019");
        host.capture("start-panel-search.png");
    }

    InstalledHost& host;
    QDir work, records;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exerciseFilePanel(InstalledHost& host, const QDir& packages, const QDir& workspace,
                       const QString& model, unsigned short port, const QString& stage)
{
    verify(port && !model.isEmpty(), "missing loopback audit endpoint or model");
    const bool restore = stage == "--file-panel-restore";
    const bool withdraw = stage == "--file-panel-withdraw";
    const bool reopen = withdraw || restore || stage == "--file-panel-reopen";
    if (restore) {
        host.showChat();
        verifyWithdrawal(host, {});
        host.install(packages.filePath(packageName), files);
    }
    if (!reopen) {
        installChat(host, packages, false);
        host.configureHistory(workspace.filePath("history"));
        host.showChat();
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.showChat();
        auto* files = host.chat()->findChild<QAbstractButton*>("LoomAiFiles");
        verify(!files || !files->isVisible(), "file button visible without Files");
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
    }
    for (const auto* id : {"llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials"})
        host.installed(QString("org.loom.ai.") + id);
    host.showChat();
    verifyProvider(host);
    if (stage == "--file-panel-stress") remount(host);
    if (!reopen) {
        PanelCase(host, workspace).run(model, QString("http://127.0.0.1:%1/v1/chat/completions").arg(port));
        if (stage == "--file-panel-update") stageUpdate(host, workspace);
        return;
    }
    const auto expected = settled(host.previewPackage((withdraw ? workspace : packages).filePath(packageName)));
    const auto active = host.installed(files);
    verify(!active.pending && active.packageHash == expected.sha256 && host.activeModuleVersion(files) == active.version,
           "reopen did not activate the reviewed Files version");
    PanelCase(host, workspace).reopen();
    const QPointer<QWidget> oldPanel = host.chat()->findChild<QWidget*>("loomAiFilePanel");
    verify(oldPanel, "no file panel after restart");
    host.setEnabled(files, false);
    verifyWithdrawal(host, oldPanel);
    host.setEnabled(files, true);
    verifyProvider(host);
    const QPointer<QWidget> restored = host.chat()->findChild<QWidget*>("loomAiFilePanel");
    auto* preview = restored->findChild<QPlainTextEdit*>("loomAiFilePreview");
    verify(preview && preview->toPlainText().isEmpty(), "new panel inherited the old preview");
    if (withdraw) {
        host.remove(files);
        verifyWithdrawal(host, restored);
    }
    std::cout << "Cold reopen and Files disable/enable restored a fresh panel.\n" << std::flush;
}
