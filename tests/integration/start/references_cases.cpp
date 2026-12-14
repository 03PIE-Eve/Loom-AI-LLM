#include "references_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/directory_reference_session.hpp>
#include <loom_ai/material_preview_session.hpp>
#include <loom_ai/skill_routing.hpp>
#include <QAbstractButton>
#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QTreeWidget>
#include <iostream>

namespace {
using namespace loom_ai::ports;
const QString filesId = "org.loom.ai.tool.files";
const QString fileName = "snapshot.txt";

class References {
public:
    References(InstalledHost& host, QDir root, const QString& model, unsigned short port)
        : host(host), root(std::move(root)), model(model),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey})),
          previews(host.service<MaterialPreviewSessionPort>({materialPreviewSessionKey})),
          directories(host.service<DirectoryReferenceSessionPort>({directoryReferenceSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& p) {
            listener = p.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        QFile data(this->root.filePath("fixture.json"));
        verify(data.open(QIODevice::ReadOnly), "missing references fixture");
        fixture = QJsonDocument::fromJson(data.readAll()).object();
        verify(listener && fixture["answers"].toArray().size() == 4 && fixture["prompts"].toArray().size() == 4 &&
               fixture["bodies"].toArray().size() == 2, "invalid references fixture");
    }

    void standalone()
    {
        click("LoomAiModel");
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model settings did not close");
        compose("@");
        choose("attach", Qt::Key_Escape);
        verify(!visible<QAbstractButton>("LoomAiFiles"), "unexpected Files plugin");
        editor()->setPlainText(prompt(0));
        send(0, 1);
    }

    void mention()
    {
        createWorkspace("Beta", "beta");
        compose("Draft @");
        choose("directory:beta-only", Qt::Key_Escape);
        editor()->clear();
        createWorkspace("Alpha", "alpha");
        compose("Directory question @");
        choose("directory:allowed", Qt::Key_Tab);
        choose("directory:allowed/chapter", Qt::Key_Right);
        choose("directory:allowed/chapter/Sprint Notes", Qt::Key_Return);
        checkMention(prompt(1));
        host.capture("start-reference-draft.png");
        send(1, 1);
        verify(state.turns.first().references.isEmpty() && state.turns.first().materialName.isEmpty() &&
               state.turns.first().searchMetadata.isEmpty() && materials(state.selectedId).isEmpty(),
               "a text-only mention granted a search or persisted a material");
    }

    void attach(int version)
    {
        const int index = version + 2;
        if (version) {
            select(2, 1);
            preview(reference(0), "answer", 0);
        } else newDraft("Alpha");
        click("LoomAiFiles");
        auto* tree = control<QTreeWidget>("loomAiFileTree");
        QTreeWidgetItem* file = nullptr;
        wait([&] {
            for (auto* item : tree->findItems(fileName, Qt::MatchExactly | Qt::MatchRecursive))
                if (item->data(0, Qt::UserRole).toString() == fileName) file = item;
            return file != nullptr;
        }, "fixture did not appear in Files");
        tree->setCurrentItem(file);
        click("loomAiAttachWorkspaceFile");
        if (visible<QWidget>("loomAiFilePanel")) click("LoomAiFiles");
        verify(control<QAbstractButton>("LoomAiRemoveAttachment")->accessibleName().contains(fileName),
               "incorrect workspace attachment");
        editor()->setPlainText(prompt(index));
        click("LoomAiSend");
        const auto* dialogId = version ? "LoomAiHistoryConsent" : "LoomAiApproveAttachment";
        control<QDialog>(dialogId);
        const auto message = control<QLabel>("LoomAiConfirmMessage")->text();
        verify(message.contains(fileName) && message.contains(endpoint) && message.contains(model),
               "missing file or model disclosure");
        click("LoomAiReject");
        wait([&] { return !visible<QDialog>(dialogId); }, "declined attachment review remained open");
        verify(!state.busy && state.turns.size() == version && editor()->toPlainText() == prompt(index),
               "declining a revision changed the draft or started a task");
        click("LoomAiSend");
        control<QDialog>(dialogId);
        send(index, version + 1, version ? "LoomAiCurrentOnly" : "LoomAiApprove");
        const auto current = reference(version);
        preview(current, "prompt", version);
        preview(current, "answer", version);
        if (version) preview(reference(0), "answer", 0);
    }

    void reopen()
    {
        verify(!root.exists("alpha/snapshot.txt"), "the live file still exists");
        select(2, 2);
        verify(state.turns.last().prompt == prompt(3) && state.turns.last().answer == answer(3),
               "second version was lost across restart");
        const auto first = reference(0), last = reference(1);
        verify(first.runId != last.runId && first.sha256 != last.sha256 && first.name == last.name,
               "two revisions were not bound to separate runs");
        for (const auto* side : {"prompt", "answer"}) {
            preview(last, side, 1);
            preview(first, side, 0);
        }
        auto bad = first;
        bad.runId = last.runId;
        denyPreview(bad);
        bad = first;
        bad.sha256 = last.sha256;
        denyPreview(bad);
        bad = first;
        bad.materialId += "-unknown";
        denyPreview(bad);
        bad = first;
        bad.historyId += "-stale";
        denyPreview(bad);
        preview(first, "answer", 0, false);
        host.capture("start-reference-reopened.png");
        select(1, 1);
        wait([&] { return !visible<QDialog>("LoomAiReferencePreview"); }, "old preview survived a conversation switch");
        verify(!visible<QAbstractButton>("LoomAiMaterialReference") && materials(first.sessionId).isEmpty(),
               "another conversation retained references");
        denyPreview(first);
        newDraft("Beta");
        denyPreview(last);
        verify(!state.busy && !visible<QAbstractButton>("LoomAiStop"), "preview launched a request");
    }

    void stale(bool replace)
    {
        if (replace) {
            verify(root.mkdir("volatile-root") && root.mkdir("volatile-root/retained"), "temporary root was not fresh");
            createWorkspace("Transient", "volatile-root");
            compose("Rejected replacement @");
            choose("directory:retained", Qt::Key_Return);
            checkMention("Rejected replacement @retained/");
            verify(root.rename("volatile-root", "old-root") && root.mkpath("volatile-root/retained"),
                   "could not substitute a same-named root");
        } else {
            newDraft("Alpha");
            const auto alpha = space("Alpha"), beta = space("Beta");
            // Both roots contain 'shared'. A path alone cannot identify its owner.
            denyDirectory({beta.id, beta.rootIdentity, "shared"});
            denyDirectory({alpha.id, beta.rootIdentity, "shared"});
            denyDirectory({alpha.id, alpha.rootIdentity, "../beta/beta-only"});
            compose("Rejected missing @");
            choose("directory:gone", Qt::Key_Return);
            checkMention("Rejected missing @gone/");
            verify(root.rmdir("alpha/gone"), "fixture directory was not empty");
        }
        const auto draft = editor()->toPlainText();
        click("LoomAiSend");
        until([&] {
            auto* label = visible<QLabel>("LoomAiError");
            return !state.busy && label && !label->text().isEmpty();
        }, "expired directory did not reject the send");
        const auto* input = visible<QPlainTextEdit>("LoomAiComposer");
        verify(input && input->toPlainText() == draft && state.turns.isEmpty() && !visible<QAbstractButton>("LoomAiStop"),
               "expired directory changed the conversation or discarded the draft");
    }

    void scopes()
    {
        wait([&] { return state.agentAvailable && state.searchAvailable; }, "installed search provider did not activate");
        newDraft("Alpha");
        compose("Ordinary @");
        choose("directory:allowed", Qt::Key_Return);
        checkMention("Ordinary @allowed/");
        editor()->clear();
        compose("/search");
        choose("search", Qt::Key_Return);
        checkScope("allowed");
        click("LoomAiRemoveAttachment");
        editor()->clear();
        QString token;
        for (const auto& preset : state.presets)
            if (skillRouteName(preset.id) == "loom.workspace-search-review@1.0.0") token = preset.id;
        verify(!token.isEmpty(), "missing versioned search skill");
        compose("/");
        choose("preset:" + token, Qt::Key_Return);
        checkScope("shared");
        click("LoomAiSend");
        verify(control<QDialog>("LoomAiApproveSearchSkill")->toolTip() == token &&
               control<QLabel>("LoomAiConfirmMessage")->text().contains("shared"),
               "changing the scope lost the explicit skill or kept an old directory");
        click("LoomAiReject");
        wait([&] { return !visible<QDialog>("LoomAiApproveSearchSkill"); }, "search disclosure remained visible");
        verify(!state.busy && state.turns.isEmpty(), "rejected skill triggered a search");
    }

private:
    QString prompt(int i) const { return fixture["prompts"].toArray().at(i).toString(); }
    QString answer(int i) const { return fixture["answers"].toArray().at(i).toString(); }
    QByteArray body(int i) const { return fixture["bodies"].toArray().at(i).toString().toUtf8(); }

    void send(int index, int count, const char* button = "LoomAiSend")
    {
        auto* approved = control<QAbstractButton>(button);
        QFile gate(root.filePath(QString("permit-%1").arg(index)));
        verify(gate.open(QIODevice::WriteOnly | QIODevice::NewOnly), "duplicate grant");
        gate.close();
        approved->click();
        wait([&] { return !state.busy && state.turns.size() == count && !state.turns.last().running; },
             "fixture request did not finish");
        const auto& saved = state.turns.last();
        verify(!state.agentAvailable && !saved.agent && !saved.cancelled && saved.prompt == prompt(index) &&
               saved.answer == answer(index), "unexpected response to direct submission");
        QFile receipt(root.filePath(QString("conversation-%1").arg(index)));
        const auto id = state.selectedId.toUtf8();
        verify(!id.isEmpty() && receipt.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
               receipt.write(id) == id.size(), "could not record conversation id");
    }

    void command(SessionCommand cmd)
    {
        settled(sessions.invoke([cmd](SessionPort& port) { return port.command(cmd); }));
    }

    void select(int index, int count)
    {
        QFile receipt(root.filePath(QString("conversation-%1").arg(index)));
        verify(receipt.open(QIODevice::ReadOnly), "missing conversation receipt");
        const auto id = QString::fromUtf8(receipt.readAll());
        command({SessionAction::Select, id, {}});
        wait([&] { return state.selectedId == id && !state.busy && state.turns.size() == count; },
             "wrong conversation after reopen");
        verify(state.turns.first().prompt == prompt(index) && state.turns.first().answer == answer(index),
               "prompt or response changed across restart");
    }

    SessionWorkspace space(const QString& name) const
    {
        for (const auto& item : state.workspaces) if (item.name == name) return item;
        throw std::runtime_error("missing references workspace");
    }

    void createWorkspace(const QString& name, const QString& path)
    {
        command({SessionAction::CreateWorkspace, {}, name});
        const auto id = state.selectedWorkspaceId;
        const auto canonical = QDir(root.filePath(path)).canonicalPath();
        verify(!canonical.isEmpty() && !id.isEmpty(), "missing fixture root");
        command({SessionAction::SetWorkspaceRoot, id, canonical});
        verify(space(name).id == id && !space(name).rootIdentity.isEmpty(), "root not bound");
    }

    void newDraft(const QString& name)
    {
        const auto id = space(name).id;
        command({SessionAction::Select, {}, id});
        wait([&] { return !state.busy && state.turns.isEmpty() && state.selectedWorkspaceId == id &&
                           state.selectedId.isEmpty(); }, "wrong new-draft owner");
    }

    void compose(const QString& trigger) const
    {
        auto* edit = editor();
        edit->clear();
        host.chat()->window()->activateWindow();
        edit->setFocus();
        wait([&] { return edit->hasFocus(); }, "composer did not gain focus");
        edit->insertPlainText(trigger);
    }

    void choose(const QString& id, int key) const
    {
        QListWidget* menu = nullptr;
        QListWidgetItem* choice = nullptr;
        wait([&] {
            menu = visible<QListWidget>("LoomAiComposerMenu");
            if (!menu) return false;
            for (int i = 0; i < menu->count(); ++i) {
                auto* row = menu->item(i);
                const auto entry = row->data(Qt::UserRole).toString();
                if (entry == id) choice = row;
                if (!entry.startsWith("directory:")) continue;
                const auto path = row->data(Qt::UserRole + 1).toString();
                verify(entry == "directory:" + path && row->text() == path.section('/', -1) + '/' &&
                       !path.contains("private-file") && !path.contains("snapshot.txt") &&
                       (state.selectedWorkspaceId == space("Beta").id ? path != "allowed" : path != "beta-only"),
                       "directory menu exposed another root or a file");
                if (id.startsWith("directory:")) {
                    const auto expected = id.mid(10);
                    verify(path.left(path.lastIndexOf('/') + 1) == expected.left(expected.lastIndexOf('/') + 1),
                           "directory menu exposed non-child paths");
                }
            }
            return choice != nullptr;
        }, "missing requested composer item");
        menu->setCurrentItem(choice);
        QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(editor(), &event);
    }

    void checkMention(const QString& expected) const
    {
        const auto* mode = visible<QAbstractButton>("LoomAiMode");
        verify(!state.busy && state.turns.isEmpty() && editor()->toPlainText() == expected + ' ' &&
               editor()->extraSelections().size() == 1 && !visible<QListWidget>("LoomAiComposerMenu") &&
               !visible<QAbstractButton>("LoomAiRemoveAttachment") && (!mode || !mode->isChecked()),
               "ordinary mention was submitted, removed, unbound or converted into search");
    }

    void checkScope(const QString& path) const
    {
        compose("Requested scope @");
        choose("directory:" + path, Qt::Key_Return);
        verify(editor()->toPlainText().trimmed() == "Requested scope" && editor()->extraSelections().isEmpty() &&
               control<QAbstractButton>("LoomAiRemoveAttachment")->accessibleName().contains(path) &&
               control<QAbstractButton>("LoomAiMode")->isChecked(),
               "explicit search mode did not consume the directory as its scope");
    }

    QVector<MaterialReference> materials(const QString& id) const
    {
        QVector<MaterialReference> result;
        checked(previews.withService([&](MaterialPreviewSessionPort& service) { result = service.materials(id); }));
        return result;
    }

    MaterialReference reference(int i) const
    {
        const auto& turn = state.turns.at(i);
        const auto refs = materials(state.selectedId);
        verify(refs.size() == state.turns.size(), "wrong revision count");
        for (const auto& item : refs) {
            if (item.runId != turn.runId) continue;
            verify(item.sessionId == state.selectedId && item.name == fileName && item.cited &&
                   item.sha256 == QCryptographicHash::hash(body(i), QCryptographicHash::Sha256).toHex() &&
                   turn.references.contains(item.materialId), "wrong cited material or digest");
            return item;
        }
        throw std::runtime_error("no current material for this run");
    }

    void preview(const MaterialReference& reference, const QString& side, int index, bool close = true) const
    {
        QAbstractButton* target = nullptr;
        wait([&] {
            for (auto* button : host.chat()->findChildren<QAbstractButton*>("LoomAiMaterialReference")) {
                if (!button->isVisible() || button->property("side").toString() != side ||
                    button->property("runId").toString() != reference.runId ||
                    button->property("materialId").toString() != reference.materialId) continue;
                verify(!target && button->accessibleName().contains(fileName), "ambiguous material button");
                target = button;
            }
            return target != nullptr;
        }, "no material button with matching side, run and id");
        target->click();
        auto* dialog = control<QDialog>("LoomAiReferencePreview");
        auto* text = control<QPlainTextEdit>("LoomAiReferenceText");
        const auto digest = control<QLabel>("LoomAiReferenceDigest")->text();
        verify(text->isReadOnly() && text->toPlainText().toUtf8() == body(index) &&
               digest.contains(QString::fromLatin1(reference.sha256)) && digest.contains(reference.materialId) &&
               digest.contains(fileName), "preview is editable, misidentified or sourced from the live file");
        if (close) dialog->reject();
    }

    void denyPreview(MaterialReference item) const
    {
        auto bytes = std::make_shared<QByteArray>();
        auto task = previews.invoke([item, bytes](MaterialPreviewSessionPort& p) { return p.preview(item, bytes); });
        until([&] { return task.isReady(); }, "invalid material preview did not settle");
        verify(!task.tryResult()->hasValue() && bytes->isEmpty(), "stale or mismatched preview leaked bytes");
    }

    void denyDirectory(DirectoryReference item) const
    {
        SubmitIntent intent;
        intent.workspaceId = state.selectedWorkspaceId;
        intent.submissionId = "invalid-" + item.workspaceId + "-" + QString::number(item.relativeDirectory.size());
        intent.text = "Rejected proof @" + item.relativeDirectory + "/";
        auto settings = host.service<ModelSettingsPort>({modelSettingsKey});
        checked(settings.withService([&](ModelSettingsPort& port) { intent.route = port.current(); }));
        verify(intent.route.endpoint == endpoint && intent.route.model == model, "wrong model route after reopen");
        plugin_runtime::CancellationSource stop;
        auto task = directories.invoke([intent, item, token = stop.token()](DirectoryReferenceSessionPort& p) {
            return p.submitWithDirectories(intent, {item}, token);
        });
        until([&] { return task.isReady(); }, "directory validation did not settle");
        verify(!task.tryResult()->hasValue() && !state.busy && state.turns.isEmpty(),
               "workspace mismatch or traversal was accepted");
    }

    template<class T> T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(id)))
                if (item->isVisible()) return item;
        return nullptr;
    }

    void wait(const std::function<bool()>& done, const char* message) const
    {
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            if (!state.turns.isEmpty() && !state.turns.last().error.isEmpty())
                throw std::runtime_error(state.turns.last().error.toStdString());
            return done();
        }, message, 10000);
    }

    template<class T> T* control(const char* id) const
    {
        T* result = nullptr;
        wait([&] { result = visible<T>(id); return result && result->isEnabled(); }, id);
        return result;
    }

    QPlainTextEdit* editor() const { return control<QPlainTextEdit>("LoomAiComposer"); }
    void click(const char* id) const { control<QAbstractButton>(id)->click(); }

    InstalledHost& host;
    QDir root;
    QString model, endpoint;
    QJsonObject fixture;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<MaterialPreviewSessionPort> previews;
    plugin_runtime::ServiceRef<DirectoryReferenceSessionPort> directories;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exerciseReferences(InstalledHost& host, const QDir& packages, const QDir& workspace,
                        const QString& model, unsigned short port, const QString& stage)
{
    verify(port && !model.isEmpty() && workspace.exists("fixture.json"), "invalid reference test parameters");
    if (stage == "--references-init") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
    }
    if (stage == "--references-mention") host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), filesId);
    if (stage == "--references-scopes") {
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
        host.configureEntry("loom.ai.harness", QJsonObject{{"journalDir", workspace.filePath("journal")}});
    } else {
        verify(!host.hasExtension("org.loom.ai.agent") && !host.hasExtension("org.loom.ai.harness"),
               "only the explicit search scope test may require Agent and Harness");
    }
    host.showChat();
    References test(host, workspace, model, port);
    if (stage == "--references-init") test.standalone();
    else if (stage == "--references-mention") test.mention();
    else if (stage == "--references-attach") test.attach(0);
    else if (stage == "--references-update") test.attach(1);
    else if (stage == "--references-reopen") test.reopen();
    else if (stage == "--references-missing") test.stale(false);
    else if (stage == "--references-replaced") test.stale(true);
    else if (stage == "--references-scopes") test.scopes();
    else throw std::runtime_error("invalid references stage");
    std::cout << stage.toStdString() << " passed.\n" << std::flush;
}
