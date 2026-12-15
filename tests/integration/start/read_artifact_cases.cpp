#include "read_artifact_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/read_artifact_session.hpp>
#include <QAbstractButton>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTemporaryDir>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class ReadArtifactCase {
public:
    explicit ReadArtifactCase(InstalledHost& app)
        : host(app), page(host.chat()), sessions(host.service<SessionPort>({sessionKey})),
          artifacts(host.service<ReadArtifactSessionPort>({readArtifactSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& port) {
            listener = port.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        verify(page && listener && state.searchAvailable && !state.selectedId.isEmpty() && !state.busy &&
               state.turns.size() == 3, "expected a saved conversation and workspace search");
    }

    void exercise()
    {
        const auto original = state.selectedId;
        QTemporaryDir corpus;
        verify(corpus.isValid(), "cannot isolate read artifact fixture");
        const auto directory = QDir(corpus.path()).canonicalPath();
        QFile file(QDir(directory).filePath(name));
        // Only the first code fits in the tool result. Select the second one from the retained original.
        const QByteArray marker = "本段唯一编号为 75429。";
        const auto selected = QByteArray(4096 - marker.size(), '=') + marker;
        const auto bytes = "SEARCHMARKER\r\nApproval code: 62418\r\n" + QByteArray(4600, '-') +
                           "\r\n" + selected + "!\r\n末尾编号为 98321。";
        verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size(),
               "cannot write the synthetic workspace document");
        file.close();

        command(SessionAction::Select);
        command(SessionAction::CreateWorkspace, {}, "Read artifact test");
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty(), "synthetic workspace was not created");
        command(SessionAction::SetWorkspaceRoot, workspace, directory);
        send("/agent");
        const auto transient = read(false);
        verify(scope().artifacts.isEmpty() && !visible<QAbstractButton>("LoomAiOpenWorkspaceReadArtifact"),
               "allowing a read also retained the file without consent");
        const auto retained = read(true);
        verify(retained != transient && scope().artifacts == QStringList{retained}, "wrong retained run");
        std::cout << "Approved two workspace reads and opted into retention only on the second.\n" << std::flush;

        const auto session = state.selectedId;
        verify(file.remove(), "cannot remove the source file before reopening the saved original");
        command(SessionAction::Select);
        command(SessionAction::Select, session);
        verify(scope().artifacts == QStringList{retained} && !state.historyApproval.isEmpty(),
               "reopened history lost its retained original or consent boundary");
        quote(bytes, QString::fromUtf8(selected));
        verify(scope().artifacts == QStringList{retained}, "quoting an excerpt retained another original");
        command(SessionAction::SetWorkspaceRoot, workspace);
        command(SessionAction::Archive, session);
        command(SessionAction::Select, original);
        send("/agent");
        verify(state.selectedId == original && state.turns.size() == 3, "read test changed the original conversation");
        std::cout << "Verified the local original, rejected 4097 bytes and sent a 4096-byte selection without history.\n"
                  << std::flush;
    }

private:
    void command(SessionAction action, const QString& id = {}, const QString& value = {})
    {
        settled(sessions.invoke([request = SessionCommand{action, id, value}](SessionPort& port) {
            return port.command(request);
        }));
    }

    ReadArtifactSnapshot scope() const
    {
        ReadArtifactSnapshot result;
        checked(artifacts.withService([&](ReadArtifactSessionPort& port) { result = port.readArtifacts(); }));
        verify(result.available && result.sessionId == state.selectedId && result.workspaceId == state.selectedWorkspaceId,
               "read artifact service unavailable or out of scope");
        return result;
    }

    template<class T>
    T* visible(const char* name) const
    {
        for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
            if (item->isVisible()) return item;
        return nullptr;
    }

    void checkUi() const
    {
        if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
            throw std::runtime_error(error->text().toStdString());
    }

    template<class T>
    T* control(const char* name) const
    {
        T* found = nullptr;
        until([&] {
            checkUi();
            found = visible<T>(name);
            return found && found->isEnabled();
        }, name);
        return found;
    }

    void click(const char* name) const { control<QAbstractButton>(name)->click(); }

    void send(const QString& text) const
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }

    SessionTurn awaitTurn(int count, bool approval, const QString& previous = {}) const
    {
        until([&] {
            checkUi();
            if (state.turns.size() < count) return false;
            const auto& turn = state.turns.last();
            verify(state.turns.size() == count && !turn.cancelled && !turn.question, "unexpected workspace turn");
            if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
            if (!turn.pendingActionId.isEmpty() && turn.pendingActionId != previous) {
                verify(approval, "extra tool approval during workspace read");
                return true;
            }
            if (state.busy || turn.running) return false;
            verify(!approval && !turn.answer.trimmed().isEmpty(), "missing workspace approval or answer");
            return true;
        }, "workspace read or excerpt did not progress", 90000);
        return state.turns.last();
    }

    QString read(bool retain)
    {
        const int count = state.turns.size() + 1;
        send("/search");
        control<QAbstractButton>("LoomAiRemoveAttachment");
        send("请先调用 search_workspace_text 工具查找字面文本 SEARCHMARKER。命中后必须再调用 read_workspace_file "
             "读取匹配文件的后续行。最后告诉我第二行的五位数字并注明文件名。");
        click("LoomAiApprove");
        const auto lookup = awaitTurn(count, true);
        verify(lookup.pendingActionSummary.contains("SEARCHMARKER") && !visible<QCheckBox>("LoomAiRetainWorkspaceReadArtifact"),
               "retention offered on search instead of the file read");
        click("LoomAiAllowTool");
        const auto request = awaitTurn(count, true, lookup.pendingActionId);
        auto* box = control<QCheckBox>("LoomAiRetainWorkspaceReadArtifact");
        verify(!box->isChecked() && request.runId == lookup.runId && request.pendingActionSummary.contains(name) &&
               request.endpoint == loopbackEndpoint() && scope().pendingReads.value(request.runId) == request.pendingActionId,
               "retention preselected or bound to the wrong read");
        if (retain) {
            box->click();
            verify(box->isChecked() && scope().artifacts.isEmpty(), "checking retention should not execute the read");
            host.capture(QDir::current().filePath("start-retain-read.png"));
        }
        click("LoomAiAllowTool");
        const auto turn = awaitTurn(count, false, request.pendingActionId);
        verify(turn.agent && turn.runId == request.runId && turn.answer.contains("62418") &&
               !turn.answer.contains("75429") && !turn.answer.contains("98321"), "wrong workspace read response");
        return turn.runId;
    }

    void quote(const QByteArray& bytes, const QString& selected)
    {
        click("LoomAiOpenWorkspaceReadArtifact");
        auto* view = control<QPlainTextEdit>("LoomAiWorkspaceReadArtifactText");
        until([&] { return !view->toPlainText().isEmpty(); }, "retained original did not load");
        const auto text = view->toPlainText();
        auto* status = control<QLabel>("LoomAiWorkspaceReadArtifactStatus");
        verify(view->isReadOnly() && text == QString::fromUtf8(bytes).replace("\r\n", "\n") &&
               status->text().contains(name) &&
               status->toolTip() == QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()),
               "retained original or SHA-256 does not match the removed source");
        auto* use = visible<QAbstractButton>("LoomAiUseWorkspaceReadArtifact");
        const auto start = text.indexOf(selected);
        verify(use && !use->isEnabled() && start > 0 && selected.toUtf8().size() == 4096 && selected.size() < 4096,
               "invalid UTF-8 excerpt fixture or empty selection allowed");
        auto cursor = view->textCursor();
        cursor.setPosition(start);
        cursor.setPosition(start + selected.size() + 1, QTextCursor::KeepAnchor);
        view->setTextCursor(cursor);
        verify(!use->isEnabled(), "accepted a 4097-byte excerpt");
        cursor.setPosition(start + selected.size(), QTextCursor::KeepAnchor);
        view->setTextCursor(cursor);
        click("LoomAiUseWorkspaceReadArtifact");
        auto* mode = visible<QAbstractButton>("LoomAiMode");
        verify(mode && !mode->isChecked() && !mode->isEnabled(), "excerpt did not lock the composer to direct chat");
        send("请列出可见资料和之前对话里的所有五位编号，仅输出编号。");
        auto* dialog = control<QDialog>("LoomAiApproveAttachment");
        const auto message = control<QLabel>("LoomAiConfirmMessage")->text();
        auto* preview = control<QPlainTextEdit>("LoomAiConfirmExcerpt");
        verify(message.contains(name) && message.contains("4096") && message.contains(loopbackEndpoint()) &&
               !visible<QAbstractButton>("LoomAiCurrentOnly") && preview->isReadOnly() && preview->toPlainText() == selected,
               "review did not isolate the exact selected text");
        verify(dialog->grab().save("start-read-excerpt.png"), "cannot capture excerpt review");
        click("LoomAiApprove");
        const auto turn = awaitTurn(3, false);
        verify(!turn.agent && !turn.materialName.isEmpty() && turn.answer.contains("75429") &&
               !turn.answer.contains("62418") && !turn.answer.contains("98321"),
               "answer did not isolate the selected excerpt from history and unselected text");
    }

    InstalledHost& host;
    QWidget* page;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<ReadArtifactSessionPort> artifacts;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
    const QString name = "launch.txt";
};
}

void exerciseReadArtifact(InstalledHost& host)
{
    ReadArtifactCase(host).exercise();
}
