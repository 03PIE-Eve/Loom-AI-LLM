#include "workbench_view.hpp"
#include "../../src/history/history_store.hpp"
#include <loom_ai/workspace_browser.hpp>

#include <QApplication>
#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QEventLoop>
#include <QTimer>
#include <QFileDialog>
#include <QFile>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QMetaObject>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QToolButton>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QShortcut>
#include <QShortcutEvent>
#include <QSpinBox>
#include <QStandardItemModel>

#include <cstdlib>
#include <iostream>
#include <optional>

using namespace loom::ai::ui;

namespace {

void require(bool condition, const char* description)
{
    if (condition) return;
    std::cerr << description << '\n';
    std::exit(EXIT_FAILURE);
}

template<class T>
T* item(const QObject& owner, const char* name)
{
    auto* found = owner.findChild<T*>(QString::fromLatin1(name));
    require(found != nullptr, name);
    return found;
}

void composerFlow(WorkbenchView& view)
{
    view.setModelSettings({QStringLiteral("replay"), {}, {}, false});
    auto* prompt = item<QPlainTextEdit>(view, "loomAiPrompt");
    auto* send = item<QPushButton>(view, "loomAiSend");
    auto* stop = item<QPushButton>(view, "loomAiStop");
    auto* list = item<QTreeWidget>(view, "loomAiSessions");
    auto* mode = item<QComboBox>(view, "loomAiMode");
    auto* newSession = item<QPushButton>(view, "loomAiNew");
    auto* history = item<QPushButton>(view, "loomAiOpenHistory");
    int newCount = 0;
    int stopCount = 0;
    int sendCount = 0;
    int historyCount = 0;
    QString selected;
    QString submitted;
    QString token;
    QString attached;
    bool allowed = false;
    bool enhanced = true;
    QObject calls;
    QObject::connect(&view, &WorkbenchView::newSessionRequested, &calls, [&] { ++newCount; });
    QObject::connect(&view, &WorkbenchView::stopRequested, &calls, [&] { ++stopCount; });
    QObject::connect(&view, &WorkbenchView::openHistoryRequested, &calls, [&] { ++historyCount; });
    QObject::connect(&view, &WorkbenchView::sessionRequested, &calls, [&](const QString& id) { selected = id; });
    QObject::connect(&view, &WorkbenchView::sendRequested, &calls,
        [&](const QString& text, const QString& path, bool allow, bool agent, const QString& id) {
            ++sendCount;
            submitted = text;
            attached = path;
            allowed = allow;
            enhanced = agent;
            token = id;
        });

    view.setHistoryRequired(true);
    require(!newSession->isEnabled() && !prompt->isEnabled(), "history gates composer");
    history->click();
    require(historyCount == 1, "open history sends one request");
    view.setHistoryRequired(false);
    newSession->click();
    require(newCount == 1 && history->isHidden(), "new conversation enabled after history opens");
    const QVector<SessionSummary> sessions{
        {QStringLiteral("one"), QStringLiteral("First")},
        {QStringLiteral("two"), QStringLiteral("Second")}};
    view.setSessions(sessions, QStringLiteral("one"));
    prompt->setPlainText(QStringLiteral(" first question "));
    require(send->isEnabled() && !mode->isEnabled(), "pure Q&A without Agent");
    send->click();
    require(sendCount == 1 && submitted == QStringLiteral("first question") && !enhanced,
        "plain prompt sent on the direct route");
    require(!prompt->toPlainText().isEmpty(), "rejected or pending send keeps the draft");
    view.acceptSend("one", token);
    require(prompt->toPlainText().isEmpty() && !send->isEnabled(), "accepted send clears the draft");

    prompt->setPlainText(QStringLiteral("draft in first session"));
    list->setCurrentItem(list->topLevelItem(1));
    require(selected == QStringLiteral("two"), "sidebar signals selection");
    view.setSessions(sessions, QStringLiteral("two"));
    require(prompt->toPlainText().isEmpty(), "next session owns its own draft");
    view.setSessions(sessions, QStringLiteral("one"));
    require(prompt->toPlainText() == QStringLiteral("draft in first session"), "return restores the draft");
    view.setRunState(true);
    require(send->isHidden() && !stop->isHidden(), "running replaces send with stop");
    stop->click();
    require(stopCount == 1, "stop signals controller");
    view.setRunState(true, true);
    require(!stop->isEnabled(), "stopping is a distinct intermediate state");
    view.setRunState(false);

    item<QPushButton>(view, "loomAiAddMaterial")->click();
    auto* picker = view.findChild<QFileDialog*>();
    require(picker != nullptr, "open text material chooser");
    const auto path = QStringLiteral("D:/work/example.md");
    require(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
        "selected path enters the current draft");
    picker->reject();
    auto* consent = item<QCheckBox>(view, "loomAiAllowMaterialUpload");
    require(consent->isHidden() && send->isEnabled(), "offline attachment does not need upload approval");
    send->click();
    require(sendCount == 2 && attached == path && !allowed, "offline send passes only the selected path");
    view.setModelSettings({QStringLiteral("vllm"), QStringLiteral("example-chat"),
        QStringLiteral("http://127.0.0.1:8000/v1/chat/completions"), false});
    require(!consent->isHidden() && !send->isEnabled(), "remote attachment requires explicit confirmation");
    require(consent->text().contains(QStringLiteral("127.0.0.1:8000")), "upload displays the target endpoint");
    consent->click();
    view.setAgentAvailable(true);
    mode->setCurrentIndex(1);
    send->click();
    require(sendCount == 3 && attached == path && allowed && enhanced, "attach, consent, and Agent selection carried through");
    view.setAgentAvailable(false);
    require(mode->currentIndex() == 0 && !mode->isEnabled(), "lost capabilities return to direct Q&A");
    view.setModelSettings({QStringLiteral("vllm"), QStringLiteral("example-chat"),
        QStringLiteral("http://127.0.0.1:8010/v1/chat/completions"), false});
    require(!send->isEnabled() && !consent->isChecked(), "changing route invalidates old upload confirmation");
}

void overlappingSends(WorkbenchView& view)
{
    QObject owner;
    QString id;
    int sent = 0;
    QObject::connect(&view, &WorkbenchView::sendRequested, &owner,
        [&](const QString&, const QString&, bool, bool, const QString& token) { id = token; ++sent; });
    auto* prompt = item<QPlainTextEdit>(view, "loomAiPrompt");
    auto* send = item<QPushButton>(view, "loomAiSend");
    const QVector<SessionSummary> sessions{{"a", "A"}, {"b", "B"}};
    view.setSessions(sessions, "a");
    prompt->setPlainText("message in A");
    view.setHistoryLoading(true);
    require(!send->isEnabled() && prompt->isEnabled(), "loading keeps draft editable");
    auto* shortcut = prompt->findChild<QShortcut*>();
    require(shortcut && QMetaObject::invokeMethod(shortcut, "activated"), "trigger send shortcut");
    require(sent == 0, "shortcut cannot submit while history is loading");
    view.setHistoryLoading(false);
    send->click();
    const auto first = id;
    view.setSessions(sessions, "b");
    prompt->setPlainText("message in B");
    send->click();
    const auto second = id;
    require(first != second && sent == 2, "submissions receive separate identities");
    view.acceptSend("a", first);
    require(prompt->toPlainText() == "message in B", "ack for A preserves active B");
    prompt->setPlainText("edit"); prompt->setPlainText("message in B");
    view.acceptSend("b", second);
    require(prompt->toPlainText() == "message in B", "new edits survive even with equal text");
    view.setSessions(sessions, "a");
    require(prompt->toPlainText().isEmpty(), "inactive accepted draft was cleared");
    view.setSessions(sessions, "b");
    send->click();
    view.rejectSend("b", id);
    view.acceptSend("b", id);
    require(prompt->toPlainText() == "message in B", "failed admission retains the draft");
}

void directImageComposerFlow()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    const QVector<SessionSummary> sessions{{"image", "Images"}, {"text", "Text"}};
    view.setSessions(sessions, "image");
    auto* prompt = item<QPlainTextEdit>(view, "loomAiPrompt");
    auto* image = item<QPushButton>(view, "loomAiAddImage");
    auto* send = item<QPushButton>(view, "loomAiSend");
    auto* consent = item<QCheckBox>(view, "loomAiAllowMaterialUpload");
    auto* attachment = item<QLabel>(view, "loomAiMaterial");
    QTemporaryDir source;
    require(source.isValid(), "temporary image attachment source");
    const auto path = source.filePath("preview.png");
    QImage png(3, 2, QImage::Format_RGB32);
    png.fill(Qt::yellow);
    require(png.save(path, "PNG"), "write image fixture");
    QFile imageFile(path);
    require(imageFile.open(QIODevice::ReadOnly), "read image fixture");
    const auto expectedDigest = QCryptographicHash::hash(imageFile.readAll(), QCryptographicHash::Sha256);
    imageFile.close();
    ModelSettings settings{"vllm", "vision-model", "http://127.0.0.1:8000/v1/chat/completions", false};
    view.setModelSettings(settings);
    prompt->setPlainText(" describe the image ");
    require(image->isHidden() && send->isEnabled(), "default model permits text and does not expose image input");
    settings.imageInputEnabled = true;
    view.setModelSettings(settings);
    require(!image->isHidden() && image->isEnabled() && consent->isHidden(), "explicit vLLM capability makes image selection available");

    auto selectImage = [&](const QString& selectedPath) {
        image->click();
        auto* chooser = item<QFileDialog>(view, "loomAiImagePicker");
        require(chooser->nameFilters().join(' ').contains("*.png *.jpg *.jpeg"), "picker lists supported image formats");
        require(QMetaObject::invokeMethod(chooser, "fileSelected", Qt::DirectConnection, Q_ARG(QString, selectedPath)),
                "local image picker publishes the selected path");
        chooser->reject();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    selectImage(path);
    require(attachment->text().contains("preview.png") && !consent->isHidden() && !consent->isChecked() && !send->isEnabled(),
            "image is visible and cannot leave before consent");
    require(consent->text().contains(settings.endpoint) && consent->text().contains(settings.model), "image consent names model and endpoint");

    QString submission, sentPath, sentPrompt;
    QByteArray sentDigest;
    int imageCalls = 0, textCalls = 0;
    bool approved = false;
    QObject calls;
    QObject::connect(&view, &WorkbenchView::imageSendRequested, &calls,
        [&](const QString& text, const QString& file, bool allow, const QString& token, const QByteArray& digest) {
            ++imageCalls;
            sentPrompt = text;
            sentPath = file;
            approved = allow;
            submission = token;
            sentDigest = digest;
        });
    QObject::connect(&view, &WorkbenchView::sendRequested, &calls, [&] { ++textCalls; });
    auto* shortcut = prompt->findChild<QShortcut*>();
    require(shortcut && QMetaObject::invokeMethod(shortcut, "activated"), "trigger image send shortcut without consent");
    require(imageCalls == 0 && textCalls == 0, "shortcut does not send an unapproved image or a fallback text");

    consent->click();
    view.setModelSettings(settings);
    require(consent->isChecked() && send->isEnabled(), "rerendering the same route preserves consent");
    settings.autoCompactContext = true;
    view.setModelSettings(settings);
    require(consent->text().contains("/tokenize") && !consent->isChecked() && !send->isEnabled(),
            "enabling attachment tokenization describes its scope and requires renewed consent");
    consent->click();
    view.setSessions(sessions, "text");
    require(attachment->isHidden() && consent->isHidden(), "image and approval respect draft ownership");
    view.setSessions(sessions, "image");
    require(consent->isChecked(), "return restores the same consented draft");
    settings.model = "other-vision-model";
    view.setModelSettings(settings);
    require(!consent->isChecked() && !send->isEnabled(), "model change invalidates image consent");
    consent->click();
    settings.endpoint = "http://127.0.0.1:8001/v1/chat/completions";
    view.setModelSettings(settings);
    require(!consent->isChecked() && !send->isEnabled(), "endpoint change invalidates image consent");
    consent->click();
    settings.imageInputEnabled = false;
    view.setModelSettings(settings);
    require(image->isHidden() && consent->isHidden() && !send->isEnabled(), "losing image capability preserves the draft without sending");
    settings.imageInputEnabled = true;
    view.setModelSettings(settings);
    require(!consent->isChecked() && !send->isEnabled(), "restored capability requires renewed consent");

    consent->click();
    view.setAgentAvailable(true);
    auto* mode = item<QComboBox>(view, "loomAiMode");
    mode->setCurrentIndex(mode->findData(true));
    require(image->isHidden() && !send->isEnabled(), "Agent mode never accepts a direct image draft");
    mode->setCurrentIndex(mode->findData(false));
    require(!consent->isChecked(), "returning from Agent requires renewed consent");
    consent->click();
    selectImage(source.filePath("missing.png"));
    require(!consent->isChecked() && !send->isEnabled() && attachment->text().contains("preview.png"),
            "unreadable replacement cannot reuse the previous approval");
    consent->click();
    png.fill(Qt::blue);
    require(png.save(path, "PNG"), "replace the original image after consent");
    send->click();
    require(imageCalls == 1 && textCalls == 0 && approved && sentPath == path && sentPrompt == "describe the image" &&
            !submission.isEmpty() && sentDigest == expectedDigest,
            "image sends through the separate direct-image entry with scoped consent");
    require(!consent->isEnabled() && !send->isEnabled(),
            "attachment approval stays fixed and duplicate sends are disabled pending submission");
    view.rejectSend("image", submission);
    require(!attachment->isHidden() && !prompt->toPlainText().isEmpty() && consent->isEnabled(),
            "rejected image send retains the draft and restores its editable approval");
    send->click();
    view.acceptSend("image", submission);
    require(imageCalls == 2 && attachment->isHidden() && consent->isHidden() && prompt->toPlainText().isEmpty(),
            "accepting the current image submission clears the draft");

    selectImage(path);
    prompt->setPlainText("Return to text");
    item<QPushButton>(view, "loomAiRemoveMaterial")->click();
    require(attachment->isHidden() && send->isEnabled(), "removing the attachment restores text-only send");
    send->click();
    require(textCalls == 1, "ordinary text still uses the original send entry");

    Message prior;
    prior.kind = Message::Kind::User;
    prior.text = "Recognize the image";
    prior.runId = "image-run";
    view.setTranscript({prior});
    require(view.findChild<QLabel*>("loomAiHistoryImage") == nullptr, "plain history has no image label");
    prior.imageName = "<sample>.png";
    view.setTranscript({prior});
    auto* historyImage = item<QLabel>(view, "loomAiHistoryImage");
    require(historyImage->text().contains(prior.imageName) && historyImage->textFormat() == Qt::PlainText,
            "loaded image metadata updates the bubble and displays the literal name");
}

void historyImagePreviewFlow()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    view.setModelSettings({QStringLiteral("replay"), {}, {}, false});
    const QVector<WorkspaceSummary> groups{{"images", "Images"}, {"other", "Other"}};
    const QVector<SessionSummary> sessions{{"first", "Original"}, {"second", "Other"}};
    view.setWorkspaces(groups, "images", false);
    view.setSessions(sessions, "first");

    Message first{Message::Kind::User, "First image"};
    first.runId = "run-1";
    view.setTranscript({first});
    require(!view.findChild<QPushButton*>("loomAiOpenHistoryImage"), "text history should not show an image preview action");
    first.imageName = "first.png";
    Message second{Message::Kind::User, "Second image"};
    second.runId = "run-2";
    second.imageName = "<second>.png";
    view.setTranscript({first, second});

    QImage fixture(3, 2, QImage::Format_RGB32);
    fixture.fill(qRgb(19, 78, 143));
    fixture.setPixel(2, 1, qRgb(231, 116, 12));
    QByteArray bytes;
    QBuffer output(&bytes);
    require(output.open(QIODevice::WriteOnly) && fixture.save(&output, "PNG"), "encode the local preview fixture");

    QStringList requests;
    QObject::connect(&view, &WorkbenchView::historyImageRequested, &view,
                     [&](const QString& conversation, const QString& run) { requests.append(conversation + '/' + run); });

    auto preview = [&] { return item<QDialog>(view, "loomAiHistoryImagePreview"); };
    auto pixels = [](QDialog& dialog) {
        return item<QLabel>(dialog, "loomAiHistoryImagePixels")->pixmap(Qt::ReturnByValue);
    };
    auto actions = view.findChildren<QPushButton*>("loomAiOpenHistoryImage");
    require(actions.size() == 2, "each stored image gets a preview action even with a text-only model");
    actions.first()->click();
    require(requests == QStringList({"first/run-1"}) && preview()->isVisible() && pixels(*preview()).isNull(),
            "preview should initially request only the selected history run");
    preview()->reject();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    actions.last()->click();
    require(requests == QStringList({"first/run-1", "first/run-2"}), "the second image should request its own run");
    view.showHistoryImage("first", first.runId, first.imageName, bytes);
    view.showHistoryImage("second", second.runId, second.imageName, bytes);
    require(pixels(*preview()).isNull(), "a completion from another run or conversation replaced the selected image");
    view.showHistoryImage("first", second.runId, second.imageName, bytes);
    const auto rendered = pixels(*preview()).toImage();
    require(rendered.size() == fixture.size() && rendered.pixel(0, 0) == fixture.pixel(0, 0) &&
            rendered.pixel(2, 1) == fixture.pixel(2, 1), "the preview should render the persisted PNG pixels");

    QPointer<QDialog> retired = preview();
    view.setWorkspaces(groups, "other", false);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.showHistoryImage("first", second.runId, second.imageName, bytes);
    require(!retired && !view.findChild<QDialog*>("loomAiHistoryImagePreview"),
            "a workspace change should retire the visible preview and ignore the old result");

    view.setWorkspaces(groups, "images", false);
    view.setSessions(sessions, "first");
    view.setTranscript({first});
    for (const auto& unavailable : {QByteArray("invalid PNG"), QByteArray{}}) {
        item<QPushButton>(view, "loomAiOpenHistoryImage")->click();
        view.showHistoryImage("first", first.runId, unavailable.isEmpty() ? QString{} : first.imageName, unavailable);
        auto* dialog = preview();
        const auto* status = item<QLabel>(*dialog, "loomAiHistoryImagePreviewStatus");
        require(dialog->isVisible() && status->isVisible() && status->text() == QStringLiteral("无法预览这张图片。") &&
                pixels(*dialog).isNull(),
                "invalid or missing snapshot should show a local failure without pixels");
        view.closeHistoryImage();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    auto* action = item<QPushButton>(view, "loomAiOpenHistoryImage");
    action->click();
    view.setHistoryLoading(true);
    require(!action->isEnabled(), "a history reload should temporarily disable image preview actions");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.showHistoryImage("first", first.runId, first.imageName, bytes);
    require(!view.findChild<QDialog*>("loomAiHistoryImagePreview"), "a pending preview should retire when history starts loading");
    view.setHistoryLoading(false);
    require(action->isEnabled(), "image preview should be available again on the same loaded transcript");

    action->click();
    retired = preview();
    view.setSessions(sessions, "second");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.showHistoryImage("first", first.runId, first.imageName, bytes);
    require(!retired && !view.findChild<QDialog*>("loomAiHistoryImagePreview"),
            "a conversation change should retire a pending image result");
}

void catalogActions(WorkbenchView& view)
{
    QObject owner;
    QString title, pinned, archived, renamed, branch, retry;
    bool showArchive = false;
    QObject::connect(&view, &WorkbenchView::catalogFilterRequested, &owner, [&](const QString& q, bool a) { title=q; showArchive=a; });
    QObject::connect(&view, &WorkbenchView::pinSessionRequested, &owner, [&](const QString& id, bool on) { if (!on) pinned=id; });
    QObject::connect(&view, &WorkbenchView::archiveSessionRequested, &owner, [&](const QString& id, bool on) { if (!on) archived=id; });
    QObject::connect(&view, &WorkbenchView::renameSessionRequested, &owner, [&](const QString& id, const QString& t) { renamed=id+t; });
    QObject::connect(&view, &WorkbenchView::branchRequested, &owner, [&](const QString& id) { branch=id; });
    QObject::connect(&view, &WorkbenchView::retryRequested, &owner, [&](const QString& id) { retry=id; });
    item<QLineEdit>(view,"loomAiCatalogSearch")->setText("%find_");
    item<QCheckBox>(view,"loomAiCatalogArchived")->click();
    require(title == "%find_" && showArchive, "filter keeps literal title and archive selection");
    view.setSessions({{"id","Old",false,true,true}}, "id");
    auto* list = item<QTreeWidget>(view, "loomAiSessions");
    auto context = [&] {
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        const auto p = list->visualItemRect(list->topLevelItem(0)).center();
        QMetaObject::invokeMethod(list,"customContextMenuRequested",Q_ARG(QPoint,p));
        return qobject_cast<QMenu*>(item<QAction>(view, "loomAiPin")->parent());
    };
    auto* menu = context();
    require(menu != nullptr,"catalog context menu");
    item<QAction>(*menu,"loomAiPin")->trigger();
    item<QAction>(*menu,"loomAiArchive")->trigger();
    item<QAction>(*menu,"loomAiCopySessionId")->trigger();
    require(QApplication::clipboard()->text() == "id", "copy action targets the stored session ID");
    item<QAction>(*menu,"loomAiRename")->trigger();
    menu->close();
    auto* input=item<QInputDialog>(view,"loomAiRenameDialog");
    input->setTextValue("New"); input->accept();
    require(renamed == "idNew" && archived == "id" && pinned == "id","catalog mutations target stored row");
    view.setTranscript({{Message::Kind::Assistant,"done",{},{},"run"}, {Message::Kind::System,"interrupted",{}, {}, {}, "task"}});
    item<QPushButton>(view,"loomAiBranch")->click();
    item<QPushButton>(view,"loomAiRetry")->click();
    require(branch=="run" && retry=="task","branch and retry carry durable identifiers");
}

void sessionCatalogOrganization()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    auto* mode = item<QComboBox>(view, "loomAiSessionCatalogMode");
    auto* tree = item<QTreeWidget>(view, "loomAiSessions");
    auto* search = item<QLineEdit>(view, "loomAiCatalogSearch");
    const auto row = [tree](int role, const QString& id) -> QTreeWidgetItem* {
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const auto data = (*it)->data(0, role);
            if (data.isValid() && data.toString() == id) return *it;
        }
        return nullptr;
    };
    const auto group = [&](const QString& id) { return row(Qt::UserRole + 5, id); };
    const auto session = [&](const QString& id) { return row(Qt::UserRole, id); };
    QStringList opened, savedCollapsed;
    QString savedMode, renamedWorkspace;
    QObject::connect(&view, &WorkbenchView::sessionRequested, &view, [&](const QString& id) { opened.append(id); });
    QObject::connect(&view, &WorkbenchView::sessionCatalogLayoutRequested, &view,
        [&](const QString& selectedMode, const QStringList& collapsed) { savedMode = selectedMode; savedCollapsed = collapsed; });
    QObject::connect(&view, &WorkbenchView::renameWorkspaceRequested, &view,
        [&](const QString& id, const QString& name) { renamedWorkspace = id + "/" + name; });

    view.setHistoryRequired(true);
    require(!mode->isEnabled(), "history storage gates the catalog layout selector");
    view.setHistoryRequired(false);
    const QVector<WorkspaceSummary> groups{{"parent", "Parent", "D:/Project"}, {"child", "Child", "d:/project/nested"},
                                          {"peer", "Peer", "D:/Project-copy"}, {"unbound", "Unbound", {}}};
    const QVector<SessionSummary> rows{{"pinned", "Parent session", true, true, false, "parent"},
                                       {"child-session", "Nested history", false, false, false, "child"},
                                       {"ungrouped", "Loose session"}};
    view.setWorkspaces(groups, {}, true);
    view.setSessions(rows, "child-session");
    require(mode->currentData().toString() == "flat" && tree->topLevelItemCount() == 3 &&
            tree->currentItem() == session("child-session"), "flat mode retains initial rows and selection");

    mode->setCurrentIndex(mode->findData("workspace"));
    require(savedMode == "workspace" && group("parent") && group("child") && !group("child")->parent() &&
            session("pinned")->parent() == group("parent") && session("pinned")->data(0, Qt::UserRole + 2).toBool() &&
            session("pinned")->text(0).contains(QStringLiteral("生成中")) && session("ungrouped")->parent() == group({}),
            "grouped layout has same-level workspaces, loose sessions and stable session roles");
    mode->setCurrentIndex(mode->findData("tree"));
    require(savedMode == "tree" && group("child")->parent() == group("parent") && group("peer") && !group("peer")->parent() &&
            group("unbound") && !group("unbound")->parent() && session("child-session")->parent() == group("child"),
            "tree layout follows registered directory ancestry without moving sessions");
    auto* parent = group("parent");
    tree->setCurrentItem(parent);
    require(opened.isEmpty() && tree->currentItem() == parent, "workspace headers accept focus without opening a session");

    const auto point = tree->visualItemRect(parent).center();
    QMetaObject::invokeMethod(tree, "customContextMenuRequested", Q_ARG(QPoint, point));
    auto* menu = qobject_cast<QMenu*>(item<QAction>(view, "loomAiRenameWorkspace")->parent());
    require(menu != nullptr, "workspace row opens the existing management menu");
    item<QAction>(*menu, "loomAiRenameWorkspace")->trigger();
    menu->close();
    auto* edit = item<QInputDialog>(view, "loomAiWorkspaceName");
    edit->setTextValue("Renamed parent");
    edit->accept();
    require(renamedWorkspace == "parent/Renamed parent", "workspace context action targets the clicked header");

    group("child")->setExpanded(false);
    group("parent")->setExpanded(false);
    require(savedCollapsed == QStringList({"child", "parent"}), "manual collapse persists by workspace ID");
    view.setSessions(rows, "child-session");
    require(group("parent") == parent && !parent->isExpanded(), "unchanged catalog keeps items and manual collapse");
    mode->setCurrentIndex(mode->findData("flat"));
    mode->setCurrentIndex(mode->findData("tree"));
    require(!group("parent")->isExpanded() && !group("child")->isExpanded(), "mode switch preserves fold preferences");
    tree->setCurrentItem(group("parent"));
    group("parent")->setExpanded(true);
    require(!session("child-session")->isSelected(), "revealing only part of the active path does not select an invisible row");
    group("child")->setExpanded(true);
    require(session("child-session")->isSelected() && tree->currentItem() == group("parent") && opened.isEmpty(),
            "expanding the active path restores the selection without moving workspace keyboard focus");
    group("child")->setExpanded(false);
    group("parent")->setExpanded(false);
    view.setCatalogFilter("Nested", false);
    view.setSessions({rows[1]}, "child-session");
    require(group("parent") && group("child") && !group("peer") && !session("pinned"),
            "filtered tree keeps only matching sessions and their ancestors");
    QMetaObject::invokeMethod(search, "returnPressed");
    require(opened == QStringList{"child-session"} && group("parent")->isExpanded() && group("child")->isExpanded() &&
            savedCollapsed.isEmpty(), "title selection expands all ancestors and opens exactly one session");

    view.setSessionCatalogLayout("tree", {"parent", "child"});
    view.setTranscript({{Message::Kind::Assistant, "Saved answer", {}, {}, "run"}});
    view.revealHistoryHit("child-session", "run", true);
    require(group("parent")->isExpanded() && group("child")->isExpanded() && opened.size() == 1 &&
            tree->currentItem() == session("child-session") && item<QPushButton>(view, "loomAiFindToggle")->isChecked(),
            "content hit reveals its sidebar ancestry and transcript without a second open request");

    mode->setCurrentIndex(mode->findData("flat"));
    view.setCatalogFilter({}, false);
    QVector<SessionSummary> longCatalog;
    for (int i = 0; i < 70; ++i) longCatalog.append({QString::number(i), QStringLiteral("Session %1").arg(i)});
    view.setSessions(longCatalog, "69");
    QApplication::processEvents();
    require(tree->viewport()->rect().intersects(tree->visualItemRect(session("69"))), "the active tail row is initially visible");
    longCatalog.prepend({"latest", "New session"});
    view.setSessions(longCatalog, "latest");
    QApplication::processEvents();
    require(tree->viewport()->rect().intersects(tree->visualItemRect(session("latest"))),
            "changing active session after a rebuild reveals the selected row instead of retaining old scroll");
}

void sessionCatalogOrdering()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    auto* order = item<QComboBox>(view, "loomAiSessionOrderMode");
    auto* tree = item<QTreeWidget>(view, "loomAiSessions");
    QStringList modeRequests, moves, selections;
    QObject::connect(&view, &WorkbenchView::sessionOrderModeRequested, &view,
        [&](const QString& mode) { modeRequests.append(mode); });
    QObject::connect(&view, &WorkbenchView::sessionReorderRequested, &view,
        [&](const QString& source, const QString& target, bool before) {
            moves.append(source + "/" + target + (before ? "/before" : "/after"));
        });
    QObject::connect(&view, &WorkbenchView::sessionRequested, &view,
        [&](const QString& id) { selections.append(id); });

    view.setHistoryRequired(true);
    require(!order->isEnabled() && !tree->dragEnabled() && order->currentData() == "recent", "order controls wait for history");
    view.setHistoryRequired(false);
    view.setHistoryLoading(true);
    require(!order->isEnabled() && !tree->dragEnabled(), "order controls wait during history reload");
    view.setHistoryLoading(false);
    require(order->isEnabled() && tree->dragEnabled(), "history enables native session dragging and mode selection");
    const auto activateMode = [order](const QString& mode) {
        order->showPopup();
        auto* popup = order->view();
        popup->setCurrentIndex(popup->model()->index(order->findData(mode), order->modelColumn(), order->rootModelIndex()));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(popup, &enter);
    };
    order->setFocus();
    activateMode("manual");
    require(modeRequests == QStringList{"manual"} && order->currentData() == "recent", "mode choice stays pending until confirmed");
    activateMode("recent");
    activateMode("recent");
    require(modeRequests == QStringList({"manual", "recent", "recent"}) && order->currentData() == "recent",
            "the focused combo can cancel a pending choice and emit repeated activations of the confirmed mode");
    view.setSessionOrderMode("manual");
    activateMode("recent");
    require(modeRequests == QStringList({"manual", "recent", "recent", "recent"}) && order->currentData() == "manual",
            "controller confirmation is silent and pending reset displays the committed mode");
    view.setSessionOrderMode("recent");

    const QVector<SessionSummary> rows{{"pinned", "Pinned", false, true, false, "a"},
        {"first", "First", false, false, false, "a"}, {"second", "Second", false, false, false, "a"},
        {"third", "Third", false, false, false, "b"}};
    view.setWorkspaces({{"a", "Workspace A", "D:/WorkspaceA"}, {"b", "Workspace B", "D:/WorkspaceB"}}, {}, true);
    view.setSessionCatalogLayout("workspace", {});
    view.setSessions(rows, "first");
    QApplication::processEvents();
    auto* group = tree->topLevelItem(0);
    auto* first = group->child(1);
    auto* second = group->child(2);
    require(tree->dragDropMode() == QAbstractItemView::InternalMove && first->flags().testFlag(Qt::ItemIsDragEnabled) &&
            !group->flags().testFlag(Qt::ItemIsDragEnabled) && !second->flags().testFlag(Qt::ItemIsDropEnabled),
            "native drags start from sessions while session rows reject a direct on-item drop");

    const auto shortcut = [tree](const QKeySequence& key) {
        for (auto* action : tree->findChildren<QShortcut*>()) {
            if (action->key() != key) continue;
            QShortcutEvent event(key, action->id());
            QApplication::sendEvent(action, &event);
            return;
        }
        require(false, "catalog keyboard shortcut exists");
    };
    shortcut(QKeySequence(Qt::SHIFT | Qt::Key_F10));
    auto* menu = qobject_cast<QMenu*>(item<QAction>(view, "loomAiMoveSessionDown")->parent());
    require(menu != nullptr, "keyboard opens the focused session's row menu");
    auto* moveDown = item<QAction>(*menu, "loomAiMoveSessionDown");
    require(!item<QAction>(*menu, "loomAiMoveSessionUp")->isEnabled() && moveDown->isEnabled() &&
            item<QAction>(*menu, "loomAiCopySessionId")->isEnabled(), "row menu keeps copy and gates moves across the pin boundary");
    moveDown->trigger();
    menu->close();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(moves == QStringList{"first/second/after"} && group->child(1) == first && tree->currentItem() == first &&
            order->currentData() == "recent", "row action emits a request and leaves the current projection intact");

    view.setSessionOrderMode("manual");
    view.setSessions({rows[0], rows[2], rows[1], rows[3]}, "first");
    group = tree->topLevelItem(0);
    first = group->child(2);
    require(first == tree->currentItem() && first->data(0, Qt::UserRole) == "first" && selections.isEmpty(),
            "confirmed projection preserves the active session without reopening it");
    shortcut(QKeySequence(Qt::ALT | Qt::Key_Down));
    require(moves.size() == 1, "keyboard movement stops at workspace group boundaries");
    shortcut(QKeySequence(Qt::ALT | Qt::Key_Up));
    require(moves == QStringList({"first/second/after", "first/second/before"}), "keyboard movement requests the same sibling order");

    view.setCatalogFilter("First", false);
    view.setSessions({rows[1], rows[3]}, "first");
    shortcut(QKeySequence(Qt::ALT | Qt::Key_Down));
    require(moves.size() == 2, "grouped filtered catalog only considers displayed siblings");

    QMimeData foreign;
    const auto orderMime = QStringLiteral("application/x-loom-session-order");
    foreign.setData(orderMime, {});
    require(tree->model()->mimeTypes().contains(orderMime) &&
            tree->model()->canDropMimeData(&foreign, Qt::MoveAction, 0, 0, QModelIndex{}),
            "Qt's native model accepts the local reorder MIME for drag indicators");
    const auto point = tree->visualItemRect(tree->currentItem()).center();
    QDragEnterEvent entered(point, Qt::MoveAction, &foreign, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tree->viewport(), &entered);
    QDropEvent dropped(point, Qt::MoveAction, &foreign, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tree->viewport(), &dropped);
    require(!entered.isAccepted() && !dropped.isAccepted() && moves.size() == 2, "Qt rejects a matching payload from outside the catalog");
}

void reportExport(WorkbenchView& view)
{
    const auto answer = QStringLiteral("# 已完成\n\n正文");
    view.setTranscript({{Message::Kind::Assistant, answer, {}, {{"原稿.md","PRIVATE SNAPSHOT","M123"}}}}, "draft content");
    item<QPushButton>(view,"loomAiReport")->click();
    auto* report = item<QDialog>(view,"loomAiReportPreview");
    require(report->findChild<QTextBrowser*>()->toPlainText().contains("M123"),"report contains reference identifier");
    QTemporaryDir temp;
    require(temp.isValid(),"temporary export directory");
    auto selectPath = [&](const QString& path) {
        item<QPushButton>(*report,"loomAiExport")->click();
        auto* picker = item<QFileDialog>(*report,"loomAiExportPath");
        require(picker->acceptMode() == QFileDialog::AcceptSave,"save picker requires user path");
        QMetaObject::invokeMethod(picker,"fileSelected",Qt::DirectConnection,Q_ARG(QString,path));
        picker->reject();
        QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    };
    selectPath(temp.filePath("missing-parent/output.md"));
    require(item<QLabel>(*report,"loomAiExportStatus")->text().contains(QStringLiteral("失败")),"export failure remains retryable");
    const auto path = temp.filePath("report.md");
    selectPath(path);
    QFile saved(path);
    require(saved.open(QIODevice::ReadOnly),"report created");
    const auto md=QString::fromUtf8(saved.readAll());
    require(md.startsWith(answer) && md.contains("M123") && md.contains(QStringLiteral("原稿.md"))
        && !md.contains("PRIVATE SNAPSHOT") && !md.contains("draft content"),"export contains durable text and citations");
    report->reject();
}

void transcriptAndApproval(WorkbenchView& view)
{
    view.setTranscript({
        {Message::Kind::User, QStringLiteral("Summarize this material."), {}, {}},
        {Message::Kind::Tool, QStringLiteral("Read selected document"), QStringLiteral("Read-only tool detail"), {}},
        {Message::Kind::Assistant, QStringLiteral("**Summary**"), {}, {{QStringLiteral("Source"), QStringLiteral("Excerpt")}}}
    }, QStringLiteral("Streaming…"));
    auto* stream = item<QLabel>(view, "loomAiStreamDraft");
    require(!stream->isHidden() && !stream->text().isEmpty(), "temporary answer is visible");
    view.setTranscript({
        {Message::Kind::User, QStringLiteral("Summarize this material."), {}, {}},
        {Message::Kind::Tool, QStringLiteral("Read selected document"), QStringLiteral("Read-only tool detail"), {}},
        {Message::Kind::Assistant, QStringLiteral("**Summary**"), {}, {{QStringLiteral("Source"), QStringLiteral("Excerpt")}}}
    });
    require(stream->isHidden() && stream->text().isEmpty(), "settling clears the temporary stream");
    auto* tool = item<QToolButton>(view, "loomAiToolProcess");
    tool->click();
    require(tool->isChecked() && tool->arrowType() == Qt::DownArrow, "tool progress can be disclosed");
    item<QPushButton>(view, "loomAiReference")->click();
    auto* preview = item<QDialog>(view, "loomAiReferencePreview");
    require(preview && preview->windowTitle() == QStringLiteral("Source")
        && preview->findChild<QPlainTextEdit*>()->isReadOnly(),
        "reference opens a read-only excerpt");
    preview->reject();

    QString approved;
    bool allow = false;
    QObject calls;
    QObject::connect(&view, &WorkbenchView::approvalRequested, &calls,
        [&](const QString& id, bool decision) { approved = id; allow = decision; });
    view.setApproval({QStringLiteral("approval-1"), QStringLiteral("Read this file?"), QStringLiteral("Selected scope")});
    auto* card = item<QFrame>(view, "loomAiApproval");
    require(!card->isHidden(), "approval supplied by the executor shows inline");
    item<QPushButton>(view, "loomAiAllow")->click();
    require(approved == QStringLiteral("approval-1") && allow, "answer carries the current approval identifier");
    approved.clear();
    auto* allowButton = item<QPushButton>(view, "loomAiAllow");
    QMouseEvent down(QEvent::MouseButtonPress, allowButton->rect().center(), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(allowButton, &down);
    require(allowButton->isDown(), "approval press started");
    view.setApproval({"other-action","Another document","New scope"});
    QMouseEvent up(QEvent::MouseButtonRelease, allowButton->rect().center(), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(allowButton, &up);
    require(approved.isEmpty(), "changing an approval between press and release cannot approve its replacement");
    view.setApproval({});
    require(card->isHidden(), "cleared request disappears");
}

void modelSettingsFlow(WorkbenchView& view)
{
    const auto id = QStringLiteral("example-chat");
    const auto endpoint = QStringLiteral("http://127.0.0.1:8000/v1/chat/completions");
    auto* modelSettings = item<QPushButton>(view, "loomAiModel");
    view.setModelSettings({QStringLiteral("vllm"), id, endpoint, true, true});
    modelSettings->click();
    auto* defaultDialog = item<QDialog>(view, "loomAiModelSettings");
    auto* defaultCompaction = item<QCheckBox>(*defaultDialog, "loomAiAutoCompactContext");
    auto* defaultTitle = item<QCheckBox>(*defaultDialog, "loomAiAutoTitle");
    require(defaultCompaction->isEnabled() && !defaultCompaction->isChecked(),
        "automatic compaction is available for standard loopback vLLM and off by default");
    require(defaultTitle->isEnabled() && !defaultTitle->isChecked(),
        "automatic title is available for standard loopback vLLM and off by default");
    defaultDialog->reject();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    view.setModelSettings({QStringLiteral("vllm"), id, endpoint, true, true, true, true});
    modelSettings->click();
    auto* dialog = item<QDialog>(view, "loomAiModelSettings");
    auto* field = item<QLineEdit>(*dialog, "loomAiApiKey");
    auto* model = item<QLineEdit>(*dialog, "loomAiModelId");
    auto* imageInput = item<QCheckBox>(*dialog, "loomAiEnableImageInput");
    auto* autoCompact = item<QCheckBox>(*dialog, "loomAiAutoCompactContext");
    auto* autoTitle = item<QCheckBox>(*dialog, "loomAiAutoTitle");
    auto* server = item<QLineEdit>(*dialog, "loomAiEndpoint");
    auto* providerPicker = item<QComboBox>(*dialog, "loomAiProvider");
    require(field->text().isEmpty() && field->echoMode() == QLineEdit::Password,
        "a saved credential is never returned and entry is masked");
    bool saved = false;
    QObject calls;
    QObject::connect(&view, &WorkbenchView::modelSettingsRequested, &calls,
        [&](const QString& provider, const QString& savedModel, const QString& url, const QString& key,
            bool clear, bool images, bool compaction, bool title) {
            saved = provider == QStringLiteral("vllm") && savedModel == id && url == endpoint
                && key == QStringLiteral("test-value") && !clear && images && compaction && title;
        });
    require(imageInput->isEnabled() && imageInput->isChecked(), "stored image capability applies to the same vLLM route");
    require(autoCompact->isEnabled() && autoCompact->isChecked() &&
        autoCompact->accessibleDescription().contains(QStringLiteral("计算 Token 数")),
        "saved compaction is available on its model and discloses local token measurement");
    require(autoTitle->isEnabled() && autoTitle->isChecked() &&
        autoTitle->accessibleDescription().contains(QStringLiteral("额外将首条问题")),
        "saved automatic title discloses the separate prompt request");
    model->setText("different-model");
    require(!imageInput->isChecked() && autoCompact->isEnabled() && !autoCompact->isChecked() && !autoTitle->isChecked(),
        "editing the model clears opt-in for the old route");
    model->setText(id);
    autoCompact->click();
    server->setText("http://127.0.0.1:8001/v1/chat/completions");
    require(autoCompact->isEnabled() && !autoCompact->isChecked(),
        "changing the local service clears old compaction consent");
    server->setText("http://127.0.0.1:8001/custom/v1/chat/completions");
    require(!autoCompact->isEnabled() && !autoTitle->isEnabled(), "custom chat paths cannot use text automation");
    server->setText("http://192.0.2.1:8000/v1/chat/completions");
    require(!autoCompact->isEnabled() && !autoTitle->isEnabled(), "non-loopback chat endpoints cannot use text automation");
    server->setText(endpoint);
    autoCompact->click();
    providerPicker->setCurrentIndex(providerPicker->findData("replay"));
    require(!autoCompact->isEnabled() && !autoCompact->isChecked(), "changing provider clears compaction consent");
    providerPicker->setCurrentIndex(providerPicker->findData("vllm"));
    require(autoCompact->isEnabled() && !autoCompact->isChecked(),
        "returning to the old route in the editor requires fresh compaction consent");
    autoCompact->click();
    autoTitle->click();
    imageInput->click();
    field->setText(QStringLiteral("test-value"));
    item<QDialogButtonBox>(*dialog, "loomAiModelActions")->button(QDialogButtonBox::Save)->click();
    require(saved && field->text().isEmpty(), "save hands capability and credential to controller then clears its credential widget");
}

void presetFlow(WorkbenchView& view)
{
    const QVector<SessionSummary> sessions{{"a", "A"}, {"b", "B"}};
    const QVector<PresetChoice> choices{{"materials","Materials"}, {"analysis","Messages"}, {"delegated-review", "委派文字审阅", false}};
    view.setSessions(sessions,"a");
    view.setAgentAvailable(true);
    view.setModelSettings({"replay",{}, {},false});
    auto* mode = item<QComboBox>(view,"loomAiMode");
    auto* preset = item<QComboBox>(view,"loomAiAgentPreset");
    auto* prompt = item<QPlainTextEdit>(view,"loomAiPrompt");
    auto* send = item<QPushButton>(view,"loomAiSend");
    QString conversation, selected, submitted, attachment, submissionId;
    bool upload = false;
    QObject owner;
    QObject::connect(&view,&WorkbenchView::presetRequested,&owner,[&](const QString& id,const QString& value){
        conversation=id; selected=value;
    });
    QObject::connect(&view,&WorkbenchView::sendRequested,&owner,
        [&](const QString&,const QString& path,bool allow,bool,const QString& token,const QString& value){
            submitted=value; attachment=path; upload=allow; submissionId=token;
        });
    view.setPresets(choices,"analysis");
    mode->setCurrentIndex(1);
    require(!preset->isHidden() && preset->currentData()=="analysis" && selected.isEmpty(),"saved selection restored silently");
    prompt->setPlainText("Analyze");
    send->click();
    require(submitted=="analysis","Run captures selected policy");
    view.setModelSettings({"vllm","qwen35-4b","http://127.0.0.1:8000/v1/chat/completions",false});
    item<QPushButton>(view, "loomAiAddMaterial")->click();
    auto* picker = view.findChild<QFileDialog*>();
    const QString sample = "D:/sample.md";
    QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString,sample));
    picker->reject();
    require(item<QCheckBox>(view,"loomAiAllowMaterialUpload")->isHidden() && send->isEnabled(),
            "message-only preset does not solicit an unused material grant");
    send->click();
    require(attachment.isEmpty() && !upload, "analysis delivers only the message to the controller");
    view.acceptSend("a",submissionId);
    require(item<QLabel>(view,"loomAiMaterial")->text().contains("sample.md"), "unused attachment stays in draft");
    auto* scope = item<QLabel>(view, "loomAiDelegationScope");
    require(scope->isHidden(), "review notice outside delegated preset");
    view.setPresets(choices, "delegated-review");
    prompt->setPlainText("Please review this paragraph.");
    require(!scope->isHidden() && scope->text().contains(QStringLiteral("仅发送本轮")) && send->isEnabled(),
            "scope missing before delegated submission");
    send->click();
    require(submitted == "delegated-review" && attachment.isEmpty() && !upload, "delegation attached an unrelated file");
    view.acceptSend("a", submissionId);
    require(item<QLabel>(view,"loomAiMaterial")->text().contains("sample.md"), "delegate consumed unrelated draft");

    preset->setCurrentIndex(0);
    QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,0));
    require(conversation=="a" && selected=="materials" && scope->isHidden(),"selected policy targets originating session");
    view.setRunState(true);
    require(!preset->isEnabled(),"in-flight Run keeps accepted policy");
    view.setRunState(false);
    view.setSessions(sessions,"b");
    view.setPresets({},"analysis");
    prompt->setPlainText("Hi");
    require(!send->isEnabled(),"missing optional port does not silently substitute saved policy");
    mode->setCurrentIndex(0);
    require(send->isEnabled() && preset->isHidden(),"direct Q&A remains available with stale policy");
    send->click();
    require(submitted.isEmpty(),"direct run carries no Agent preset");
    view.setPresets({},{});
    mode->setCurrentIndex(1);
    require(preset->isHidden() && send->isEnabled(),"legacy Agent without optional interface is usable");
}

void historySearchScope(WorkbenchView& view)
{
    const QVector<WorkspaceSummary> groups{{"g", "Project"}};
    view.setWorkspaces(groups, "g", false);
    item<QPushButton>(view, "loomAiHistorySearch")->click();
    auto* dialog = item<QDialog>(view, "loomAiHistorySearchDialog");
    auto* query = item<QLineEdit>(*dialog, "loomAiHistoryQuery");
    auto* list = item<QListWidget>(*dialog, "loomAiHistoryHits");
    auto* index = item<QCheckBox>(*dialog, "loomAiIndexedHistorySearch");
    require(!index->isChecked(), "history search uses literal matching by default");
    int cancellations = 0;
    bool indexed = false;
    QObject::connect(&view, &WorkbenchView::historySearchRequested, dialog, [&](const QString& id, const QString&) {
        if (id.isEmpty()) ++cancellations;
    });
    QObject::connect(&view, &WorkbenchView::indexedHistorySearchRequested, dialog, [&](bool enabled) { indexed = enabled; });
    const QVector<HistorySearchHit> hits{{"c", "r", "visible title", "result", false}};
    auto request = [&](const QString& term) {
        QString token;
        QEventLoop loop;
        QObject::connect(&view, &WorkbenchView::historySearchRequested, &loop, [&](const QString& id, const QString& text) {
            if (text == term) { token = id; loop.quit(); }
        });
        query->setText(term);
        QTimer::singleShot(1500, &loop, &QEventLoop::quit);
        loop.exec();
        require(!token.isEmpty(), "content query missing after debounce");
        return token;
    };
    const auto first = request("one");
    view.setHistorySearchResults(first, hits);
    require(list->count() == 1, "current content hit not displayed");
    const auto second = request("two");
    view.setHistorySearchResults(first, hits);
    require(list->count() == 0, "obsolete content query repopulated the list");
    view.setHistorySearchResults(second, hits);
    require(list->count() == 1, "updated content query lost");
    const auto beforeClear = cancellations;
    query->clear();
    require(cancellations == beforeClear + 1 && list->count() == 0, "clearing text must cancel without waiting for a new query");
    const auto third = request("three");
    view.setHistorySearchResults(third, hits);
    const auto beforeToggle = cancellations;
    index->click();
    view.setHistorySearchResults(third, hits);
    require(indexed && cancellations == beforeToggle + 1 && list->count() == 0, "changing matching mode must retire earlier hits");
    view.setWorkspaces(groups, {}, false);
    require(!dialog->isVisible(), "scope change retained old hits");
    view.setHistorySearchResults(second, hits);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    item<QPushButton>(view, "loomAiHistorySearch")->click();
    auto* reopened = item<QDialog>(view, "loomAiHistorySearchDialog");
    require(item<QCheckBox>(*reopened, "loomAiIndexedHistorySearch")->isChecked(), "reopening should retain selected search mode");
    view.setHistorySearchResults(second, hits);
    require(item<QListWidget>(*reopened, "loomAiHistoryHits")->count() == 0, "old result delivered to a new window");
    reopened->reject();
}

void workspaceAgentSearch()
{
    WorkbenchView view;
    view.show();
    view.setHistoryRequired(false);
    view.setSessions({{"session", "Project"}}, "session");
    view.setAgentAvailable(true);
    view.setPresets({{"workspace-search", "Search", false}}, "workspace-search");
    const files::WorkspaceRoot root{"C:/private/example", "root-identity"};
    const files::WorkspaceSearchScope scope{"workspace", root, "chosen"};
    view.setFileScope("workspace", root, true);
    view.setWorkspaceSearchScope({"workspace", root, {}});
    item<QComboBox>(view, "loomAiMode")->setCurrentIndex(1);
    item<QPlainTextEdit>(view, "loomAiPrompt")->setPlainText("find proof");
    auto* picker = item<QComboBox>(view, "loomAiWorkspaceSearchScope");
    auto* send = item<QPushButton>(view, "loomAiSend");
    require(!picker->isHidden() && send->isEnabled(), "search scope unavailable on a usable root");
    picker->setCurrentIndex(1);
    require(!send->isEnabled(), "missing directory silently broadened search");
    view.fileBrowser()->showPanel();
    auto* tree = item<QTreeWidget>(view, "loomAiFileTree");
    auto* directory = new QTreeWidgetItem(tree, {"chosen"});
    directory->setData(0, Qt::UserRole, "chosen");
    directory->setData(0, Qt::UserRole + 1, true);
    tree->setCurrentItem(directory);
    QString token;
    QObject::connect(&view, &WorkbenchView::sendRequested, &view,
        [&](const QString&, const QString&, bool, bool, const QString& id, const QString&) { token = id; });
    require(send->isEnabled() && picker->currentText().contains("chosen"), "selected folder was not reflected at send");
    send->click();
    require(!token.isEmpty() && files::workspaceSearchScopeDigest(view.submittedSearch("session", token)) ==
        files::workspaceSearchScopeDigest(scope), "submitted search did not capture the chosen folder and root");

    const QByteArray digest(64, 'a');
    const files::WorkspaceMatches matches{{{"chosen/config.txt", 3, "PRIVATE_EXCERPT", digest}}, 0, false};
    auto metadata = workspaceSearchMetadata(scope, "proof", matches);
    require(!metadata.isEmpty() && !metadata.contains(root.path) && !metadata.contains("PRIVATE_EXCERPT"),
            "search history exposed an absolute path or excerpt");
    auto wrongPath = matches;
    wrongPath.matches[0].relativeFile = "elsewhere/config.txt";
    require(workspaceSearchMetadata(scope, "proof", wrongPath).isEmpty(), "search card accepted an out-of-scope path");
    Message report{Message::Kind::Assistant, "result"};
    report.runId = "run";
    report.workspaceSearch = std::move(metadata);
    view.setTranscript({report}, {});
    int previews = 0;
    QObject::connect(view.fileBrowser(), &WorkspaceBrowser::previewRequested, &view,
        [&](const QString&, const QString& path, const QByteArray& expected) {
            require(path == "chosen/config.txt" && expected == digest, "verified preview lost the path or digest");
            ++previews;
        });
    auto open = [&] {
        item<QPushButton>(view, "loomAiOpenWorkspaceSearchResults")->click();
        auto* dialog = item<QDialog>(view, "loomAiWorkspaceSearchResults");
        require(item<QListWidget>(*dialog, "loomAiWorkspaceSearchResultRows")->count() == 1, "search hit card did not render");
        item<QPushButton>(*dialog, "loomAiOpenWorkspaceSearchMatch")->click();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    view.setWorkspaceSearchScope({"workspace", {root.path, "replacement"}, {}});
    open();
    require(previews == 0, "stale workspace identity opened a historical hit");
    view.setWorkspaceSearchScope({"workspace", root, {}});
    open();
    require(previews == 1, "verified historical hit did not open using the local preview");
}

void workspaceAgentPatternResults()
{
    WorkbenchView view;
    view.show();
    view.setHistoryRequired(false);
    view.setSessions({{"session", "Project"}}, "session");
    const files::WorkspaceRoot root{"C:/private/example", "root-identity"};
    const files::WorkspaceSearchScope scope{"workspace", root, "chosen"};
    view.setFileScope("workspace", root, true);
    view.setWorkspaceSearchScope({"workspace", root, {}});

    Message report{Message::Kind::Assistant, "result"};
    report.runId = "run";
    auto openHit = [&](const QString& metadata, const QString& matchLabel) {
        report.workspaceSearch = metadata;
        view.setTranscript({report}, {});
        item<QPushButton>(view, "loomAiOpenWorkspaceSearchResults")->click();
        auto* dialog = item<QDialog>(view, "loomAiWorkspaceSearchResults");
        auto* rows = item<QListWidget>(*dialog, "loomAiWorkspaceSearchResultRows");
        require(rows->count() == 1 && rows->item(0)->text() == matchLabel, "pattern hit card rendered the wrong path or line");
        item<QPushButton>(*dialog, "loomAiOpenWorkspaceSearchMatch")->click();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    QString request;
    QString path;
    QByteArray expectedDigest;
    QObject::connect(view.fileBrowser(), &WorkspaceBrowser::previewRequested, &view,
        [&](const QString& id, const QString& file, const QByteArray& expected) {
            request = id;
            path = file;
            expectedDigest = expected;
        });

    files::WorkspaceQueryResult paths;
    paths.paths.append({"chosen/config.txt", 123456});
    const files::WorkspaceQuerySpec glob{files::WorkspaceQueryKind::Glob, "*.txt", {}};
    const auto pathMetadata = workspaceQueryMetadata(scope, glob, paths);
    require(!pathMetadata.isEmpty() && !pathMetadata.contains(root.path), "path hit metadata exposed the absolute root");
    auto outside = paths;
    outside.paths[0].relativeFile = "chosen-other/config.txt";
    require(workspaceQueryMetadata(scope, glob, outside).isEmpty(), "pattern card accepted an out-of-scope path");
    view.setFileScope("workspace", {root.path, "replacement-root"}, true);
    openHit(pathMetadata, "chosen/config.txt");
    require(request.isEmpty(), "pattern card reopened a different root in the file browser");
    view.setFileScope("workspace", root, true);
    openHit(pathMetadata, "chosen/config.txt");
    require(!request.isEmpty() && path == "chosen/config.txt" && expectedDigest.isEmpty(), "path hit did not request a verified preview");

    const auto utf8 = QStringLiteral("header\r\n😀match end\r\n").toUtf8();
    const auto digest = QCryptographicHash::hash(utf8, QCryptographicHash::Sha256).toHex();
    const files::WorkspaceQuerySpec regex{files::WorkspaceQueryKind::Regex, "m.tch", "*.txt"};
    files::WorkspaceQueryResult matches;
    matches.matches.append({{"chosen/config.txt", 2, "PRIVATE_EXCERPT", digest}, 2, 5});
    const auto regexMetadata = workspaceQueryMetadata(scope, regex, matches);
    require(!regexMetadata.isEmpty() && regexMetadata.contains("*.txt") && !regexMetadata.contains("PRIVATE_EXCERPT") &&
            !regexMetadata.contains(root.path), "regex metadata lost its filter or retained source content");
    auto invalid = matches;
    invalid.matches[0].length = -1;
    require(workspaceQueryMetadata(scope, regex, invalid).isEmpty(), "regex card accepted an invalid range");
    request.clear();
    openHit(regexMetadata, QStringLiteral("chosen/config.txt · 第 2 行"));
    require(!request.isEmpty() && path == "chosen/config.txt" && expectedDigest == digest, "regex hit lost its preview digest");
    auto* preview = item<QPlainTextEdit>(view, "loomAiFilePreview");
    view.fileBrowser()->previewResult(request, {utf8, digest}, {});
    require(preview->textCursor().selectedText() == "match", "reopened regex hit lost its UTF-16 range");
    openHit(regexMetadata, QStringLiteral("chosen/config.txt · 第 2 行"));
    view.fileBrowser()->previewResult(request, {"replaced", digest}, {});
    require(preview->toPlainText().isEmpty(), "reopened regex hit accepted stale content");
}

class BrowserProvider final : public files::WorkspaceBrowserPort {
public:
    class Panel final : public files::WorkspaceBrowserPanel {
    public:
        Panel(BrowserProvider& owner, files::WorkspaceBrowserCallbacks callbacks)
            : events(std::move(callbacks)), owner_(owner) {}
        ~Panel() override { owner_.panel = nullptr; ++owner_.destroyed; }
        QWidget& widget() noexcept override { return widget_; }
        void setScope(const files::WorkspaceBrowserScope& next) override { scope = next; }
        void open(const files::WorkspaceBrowserTarget& target, const QString& literalQuery) override
        {
            opened = target;
            query = literalQuery;
        }

        files::WorkspaceBrowserCallbacks events;
        files::WorkspaceBrowserScope scope;
        std::optional<files::WorkspaceBrowserTarget> opened;
        QString query;
    private:
        BrowserProvider& owner_;
        QWidget widget_;
    };

    std::unique_ptr<files::WorkspaceBrowserPanel> create(files::WorkspaceBrowserCallbacks events) override
    {
        if (beforeCreate) beforeCreate();
        auto mount = std::make_unique<Panel>(*this, std::move(events));
        panel = mount.get();
        return mount;
    }

    Panel* panel = nullptr;
    int destroyed = 0;
    std::function<void()> beforeCreate;
};

void contributedBrowserLifecycle()
{
    BrowserProvider provider;
    auto view = std::make_unique<WorkbenchView>();
    view->show();
    view->setHistoryRequired(false);
    view->setModelSettings({QStringLiteral("replay"), {}, {}, false});
    view->setSessions({{"session", "Project"}}, "session");
    const files::WorkspaceRoot root{"C:/first", "first-root"};
    view->setFileScope("workspace", root, true);
    auto* browse = item<QPushButton>(*view, "loomAiBrowseFiles");
    QPointer<WorkspaceBrowser> legacy = view->fileBrowser();
    browse->click();
    require(!legacy->isHidden(), "Files data-only compatibility panel did not open");

    plugin_runtime::CancellationSource binding;
    view->attachWorkspaceBrowser(provider, binding.token());
    require(provider.panel && provider.panel->scope.workspaceId == "workspace" &&
            provider.panel->scope.root.identity == root.identity && provider.panel->scope.available,
            "hot-mounted browser did not receive the existing scope");
    browse->click();
    QPointer<QWidget> mounted = &provider.panel->widget();
    require(!mounted->isHidden() && (!legacy || legacy->isHidden()),
            "opening the contributed browser also opened the compatibility panel");

    QString requested;
    QObject::connect(view.get(), &WorkbenchView::workspaceRootRequested, view.get(),
        [&](const QString& workspace, const QString& path) {
            require(workspace == "workspace", "contributed browser changed a different workspace");
            requested = path;
        });
    const auto previous = provider.panel->scope.revision;
    const auto oldEvents = provider.panel->events;
    view->setFileScope("other", {"C:/other", "other-root"}, true);
    view->setFileScope("workspace", root, true);
    browse->click();
    const auto active = provider.panel->scope.revision;
    require(active != previous, "scope revision was recycled after changing workspace and returning");

    const QByteArray digest(64, 'a');
    auto* prompt = item<QPlainTextEdit>(*view, "loomAiPrompt");
    auto* send = item<QPushButton>(*view, "loomAiSend");
    QString submission;
    QObject::connect(view.get(), &WorkbenchView::sendRequested, view.get(),
        [&](const QString&, const QString&, bool, bool, const QString& id, const QString&) { submission = id; });
    auto submit = [&] {
        submission.clear();
        prompt->setPlainText("Read the selected file");
        send->click();
        require(!submission.isEmpty(), "browser attachment test could not submit a direct question");
        const auto choice = view->submittedFile("session", submission);
        view->rejectSend("session", submission);
        return choice;
    };
    oldEvents.rootRequested(previous, "C:/obsolete");
    oldEvents.attachmentSelected(previous, "old.txt", digest);
    require(requested.isEmpty() && submit().digest.isEmpty(), "stale browser callbacks survived an A-B-A scope change");

    provider.panel->events.attachmentSelected(active, "current.txt", digest);
    const auto choice = submit();
    require(choice.relative == "current.txt" && choice.digest == digest && choice.workspace == "workspace" &&
            choice.root.path == root.path && choice.root.identity == root.identity,
            "contributed file choice was not bound to the current scope and captured digest");
    provider.panel->events.rootRequested(active, "C:/current");
    require(requested == "C:/current", "the current panel could not request a root change");

    requested.clear();
    mounted->hide();
    browse->click();
    const auto reopened = provider.panel->scope.revision;
    oldEvents.rootRequested(active, "C:/before-reopen");
    require(reopened != active && requested.isEmpty(), "reopening accepted a callback from the previous view");
    view->setSessions({{"session", "Project"}, {"other", "Other", false, false, false, "workspace"}}, "other");
    oldEvents.rootRequested(reopened, "C:/previous-conversation");
    require(provider.panel->scope.revision != reopened && requested.isEmpty(),
            "switching conversations in one workspace retained an earlier panel grant");

    const auto retired = provider.panel->scope.revision;
    binding.requestCancel();
    requested.clear();
    oldEvents.rootRequested(retired, "C:/after-cancellation");
    require(requested.isEmpty(), "a cancelled provider could still request a root change");
    view->detachWorkspaceBrowser();
    require(mounted.isNull() && !provider.panel && provider.destroyed == 1,
            "detach returned before destroying the contributed panel");
    browse->click();
    require(view->fileBrowser() && !view->fileBrowser()->isHidden(), "retiring the contribution did not restore data-only browsing");

    plugin_runtime::CancellationSource nextBinding;
    view->attachWorkspaceBrowser(provider, nextBinding.token());
    require(provider.panel, "browser contribution could not be mounted again");
    mounted = &provider.panel->widget();
    view.reset();
    require(mounted.isNull() && !provider.panel && provider.destroyed == 2,
            "closing the workbench retained the provider's panel");
}

void coldSearchPreviewHandoff()
{
    const files::WorkspaceRoot root{"C:/workspace", "root-identity"};
    const files::WorkspaceSearchScope scope{"workspace", root, "chosen"};
    const QByteArray digest(64, 'b');
    const files::WorkspaceMatch line{"chosen/proof.txt", 2, {}, digest};
    const auto openThenMount = [&](const QString& metadata, bool changeRoot = false) {
        require(!metadata.isEmpty(), "invalid cold-search result fixture");
        BrowserProvider provider;
        WorkbenchView view;
        view.show();
        view.setHistoryRequired(false);
        view.setSessions({{"session", "Project"}}, "session");
        view.setFileScope(scope.workspaceId, root, true);
        view.setWorkspaceSearchScope({scope.workspaceId, root, {}});
        Message report{Message::Kind::Assistant, "result"};
        report.runId = "run";
        report.workspaceSearch = metadata;
        view.setTranscript({report}, {});
        item<QPushButton>(view, "loomAiOpenWorkspaceSearchResults")->click();
        auto* dialog = item<QDialog>(view, "loomAiWorkspaceSearchResults");
        item<QPushButton>(*dialog, "loomAiOpenWorkspaceSearchMatch")->click();
        require(view.fileBrowser()->isVisible(), "opening the saved result did not start a legacy preview");

        if (changeRoot) provider.beforeCreate = [&] {
            view.setFileScope(scope.workspaceId, {root.path, "changed-root"}, true);
        };
        view.attachWorkspaceBrowser(provider, {});
        require(provider.panel && provider.panel->widget().isVisible() && view.fileBrowser()->isHidden(),
                "mount did not replace the visible fallback browser");
        return std::make_pair(provider.panel->opened, provider.panel->query);
    };

    files::WorkspaceQueryResult paths;
    paths.paths.append({line.relativeFile, 1234});
    const auto glob = workspaceQueryMetadata(scope, {files::WorkspaceQueryKind::Glob, "*.txt", {}}, paths);
    const auto openedPath = openThenMount(glob);
    const auto* path = openedPath.first ? std::get_if<files::WorkspacePathMatch>(&*openedPath.first) : nullptr;
    require(path && path->relativeFile == line.relativeFile, "mount lost the pending Glob path preview");
    require(!openThenMount(glob, true).first, "mount replayed a result after the workspace root changed");

    files::WorkspaceQueryResult matches;
    matches.matches.append({line, 2, 5});
    const auto openedRegex = openThenMount(workspaceQueryMetadata(scope, {files::WorkspaceQueryKind::Regex, "pr..f", "*.txt"}, matches));
    const auto* regex = openedRegex.first ? std::get_if<files::WorkspaceRegexMatch>(&*openedRegex.first) : nullptr;
    require(regex && regex->match.relativeFile == line.relativeFile && regex->match.line == line.line &&
            regex->match.sha256 == digest && regex->column == 2 && regex->length == 5,
            "mount lost the pending Regex digest or UTF-16 range");

    const auto openedLiteral = openThenMount(workspaceSearchMetadata(scope, "proof", {{line}, 0, false}));
    const auto* literal = openedLiteral.first ? std::get_if<files::WorkspaceMatch>(&*openedLiteral.first) : nullptr;
    require(literal && literal->relativeFile == line.relativeFile && literal->line == line.line && literal->sha256 == digest &&
            openedLiteral.second == "proof", "mount lost the pending literal hit or query");
}

void workspaceSearchArtifactResults()
{
    BrowserProvider provider;
    WorkbenchView view;
    view.show();
    const files::WorkspaceRoot root{"C:/workspace", "root"};
    const files::WorkspaceSearchScope scope{"workspace", root, "chosen"};
    const QByteArray digest(64, 'a');
    const files::WorkspaceMatch compactHit{"chosen/project.txt", 2, {}, digest};
    const files::WorkspaceQuerySpec query{files::WorkspaceQueryKind::Regex, "proof", "*.txt"};
    files::WorkspaceQueryResult compact;
    compact.matches.append({compactHit, 1, 5});
    compact.truncated = true;
    compact.skippedFiles = 1;
    Message report{Message::Kind::Assistant, "result"};
    report.runId = "run";
    report.workspaceSearch = workspaceQueryMetadata(scope, query, compact);
    require(!report.workspaceSearch.isEmpty(), "invalid compact result fixture");
    view.setSessions({{"session", "Project"}}, "session");
    view.setFileScope(scope.workspaceId, root, true);
    view.setWorkspaceSearchScope({scope.workspaceId, root, {}});
    view.attachWorkspaceBrowser(provider, {});
    view.setTranscript({report}, {});

    const auto showRows = [&] {
        auto* dialog = item<QDialog>(view, "loomAiWorkspaceSearchResults");
        require(dialog->isVisible(), "workspace result dialog did not open");
        return item<QListWidget>(*dialog, "loomAiWorkspaceSearchResultRows");
    };
    const auto dismiss = [&] {
        view.dismissWorkspaceSearchArtifact();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    item<QPushButton>(view, "loomAiOpenWorkspaceSearchResults")->click();
    require(showRows()->count() == 1, "legacy card did not show the compact result");
    dismiss();

    int requests = 0;
    QObject::connect(&view, &WorkbenchView::workspaceSearchArtifactRequested, &view,
        [&](const QString& conversation, const QString& run) {
            require(conversation == "session" && run == "run", "artifact lookup lost the card owner");
            ++requests;
        });
    report.hasWorkspaceSearchArtifact = true;
    view.setTranscript({report}, {});
    item<QPushButton>(view, "loomAiOpenWorkspaceSearchResults")->click();
    require(requests == 1 && !view.findChild<QDialog*>("loomAiWorkspaceSearchResults"),
            "artifact card did not delegate to the guarded lookup");

    const auto hit = [&](const QString& path, int line, int column, const QString& excerpt) {
        return QJsonObject{{"file", path}, {"line", line}, {"sha256", QString::fromLatin1(digest)},
                           {"column", column}, {"length", 5}, {"excerpt", excerpt}};
    };
    const auto original = hit(compactHit.relativeFile, 2, 1, " proof");
    const auto artifactFor = [&](const QJsonArray& rows) {
        const auto body = QJsonDocument(QJsonObject{{"kind", "regex"}, {"hits", rows},
            {"truncated", false}, {"skipped_files", 1}}).toJson(QJsonDocument::Compact);
        return files::WorkspaceSearchArtifact{body, files::workspaceSearchArtifactDigest(body)};
    };
    const auto artifact = artifactFor({hit("chosen/skipped.txt", 2, 0, "proof"), original,
                                      hit("chosen/else.txt", 7, 2, "  proof in a local excerpt")});
    view.showWorkspaceSearchArtifact("session", report.workspaceSearch, artifact);
    auto* full = showRows();
    require(full->count() == 3, "valid full result did not preserve rows skipped by the model projection");
    full->setCurrentRow(2);
    auto* dialog = item<QDialog>(view, "loomAiWorkspaceSearchResults");
    require(item<QPlainTextEdit>(*dialog, "loomAiWorkspaceSearchResultExcerpt")->toPlainText() == "  proof in a local excerpt",
            "full result did not display the selected local excerpt");
    item<QPushButton>(*dialog, "loomAiOpenWorkspaceSearchMatch")->click();
    require(provider.panel && provider.panel->opened, "full result did not request a Files preview");
    const auto* opened = std::get_if<files::WorkspaceRegexMatch>(&*provider.panel->opened);
    require(opened && opened->match.relativeFile == "chosen/else.txt" && opened->match.line == 7 &&
            opened->match.sha256 == digest && opened->column == 2 && opened->length == 5,
            "full result preview lost its approved file identity or UTF-16 range");
    dismiss();

    auto corrupted = artifact;
    corrupted.sha256[0] = corrupted.sha256[0] == '0' ? '1' : '0';
    const auto outside = artifactFor({original, hit("neighbor/else.txt", 7, 2, "  proof")});
    const auto unbound = artifactFor({hit("chosen/one.txt", 2, 0, "proof"), hit("chosen/two.txt", 3, 2, "  proof")});
    for (const auto& stale : {std::optional<files::WorkspaceSearchArtifact>{}, std::optional{corrupted},
                             std::optional{outside}, std::optional{unbound}}) {
        view.showWorkspaceSearchArtifact("session", report.workspaceSearch, stale);
        require(showRows()->count() == 1 && !view.findChild<QPlainTextEdit*>("loomAiWorkspaceSearchResultExcerpt"),
                "a missing or invalid artifact exposed rows beyond the compact result");
        dismiss();
    }

    view.showWorkspaceSearchArtifact("session", report.workspaceSearch, artifact);
    require(showRows()->count() == 3, "valid artifact did not reopen");
    view.setFileScope(scope.workspaceId, {root.path, "changed"}, true);
    require(!item<QDialog>(view, "loomAiWorkspaceSearchResults")->isVisible(),
            "changing the workspace root left a full result on screen");
    dismiss();
    view.showWorkspaceSearchArtifact("session", report.workspaceSearch, artifact);
    require(showRows()->count() == 1, "an old workspace root received the full result");
    dismiss();

    view.setFileScope(scope.workspaceId, root, true);
    view.showWorkspaceSearchArtifact("session", report.workspaceSearch, artifact);
    require(showRows()->count() == 3, "valid artifact did not reopen after returning to the original root");
    view.setHistoryLoading(true);
    require(!item<QDialog>(view, "loomAiWorkspaceSearchResults")->isVisible(),
            "reloading history left a full result on screen");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.setHistoryLoading(false);
    view.setSessions({{"other", "Different conversation"}}, "other");
    view.showWorkspaceSearchArtifact("session", report.workspaceSearch, artifact);
    require(!view.findChild<QDialog*>("loomAiWorkspaceSearchResults"), "a different conversation received the result");
}

void contributedBrowserSearchResults()
{
    BrowserProvider provider;
    WorkbenchView view;
    view.show();
    view.setHistoryRequired(false);
    view.setSessions({{"session", "Project"}}, "session");
    view.setAgentAvailable(true);
    view.setPresets({{"workspace-search", "Search", false}}, "workspace-search");
    const files::WorkspaceRoot root{"C:/workspace", "root-identity"};
    const files::WorkspaceSearchScope scope{"workspace", root, "chosen"};
    view.setFileScope("workspace", root, true);
    view.setWorkspaceSearchScope({"workspace", root, {}});
    plugin_runtime::CancellationSource binding;
    view.attachWorkspaceBrowser(provider, binding.token());
    require(provider.panel, "workspace browser did not mount for history results");
    item<QPushButton>(view, "loomAiBrowseFiles")->click();
    item<QComboBox>(view, "loomAiMode")->setCurrentIndex(1);
    item<QPlainTextEdit>(view, "loomAiPrompt")->setPlainText("find proof");
    auto* picker = item<QComboBox>(view, "loomAiWorkspaceSearchScope");
    auto* send = item<QPushButton>(view, "loomAiSend");
    const auto previous = provider.panel->scope.revision;
    view.setFileScope("workspace", {root.path, "replacement-root"}, true);
    view.setFileScope("workspace", root, true);
    picker->setCurrentIndex(1);
    provider.panel->events.directorySelected(previous, "obsolete");
    require(!send->isEnabled(), "an empty contributed directory broadened the workbench search scope");
    provider.panel->events.directorySelected(provider.panel->scope.revision, "chosen");
    QString submission;
    QObject::connect(&view, &WorkbenchView::sendRequested, &view,
        [&](const QString&, const QString&, bool, bool, const QString& id, const QString&) { submission = id; });
    send->click();
    require(!submission.isEmpty() && files::workspaceSearchScopeDigest(view.submittedSearch("session", submission)) ==
            files::workspaceSearchScopeDigest(scope), "provider directory did not become the approved run scope");

    auto openHit = [&](const QString& metadata) {
        require(!metadata.isEmpty(), "invalid history fixture");
        provider.panel->opened.reset();
        Message report{Message::Kind::Assistant, "result"};
        report.runId = "run";
        report.workspaceSearch = metadata;
        view.setTranscript({report}, {});
        item<QPushButton>(view, "loomAiOpenWorkspaceSearchResults")->click();
        auto* dialog = item<QDialog>(view, "loomAiWorkspaceSearchResults");
        item<QPushButton>(*dialog, "loomAiOpenWorkspaceSearchMatch")->click();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    const QByteArray digest(64, 'b');
    const files::WorkspaceMatch line{"chosen/proof.txt", 2, {}, digest};
    const auto literal = workspaceSearchMetadata(scope, "proof", {{line}, 0, false});
    view.setFileScope("workspace", {root.path, "replacement-root"}, true);
    openHit(literal);
    require(!provider.panel->opened, "history card opened a target on a different mounted root");
    view.setFileScope("workspace", root, true);
    openHit(literal);
    const auto* match = provider.panel->opened ? std::get_if<files::WorkspaceMatch>(&*provider.panel->opened) : nullptr;
    require(match && match->sha256 == digest && match->line == line.line && provider.panel->query == "proof",
            "historical text target lost the digest, line or literal query at the mount boundary");

    files::WorkspaceQueryResult paths;
    paths.paths.append({line.relativeFile, 1234});
    openHit(workspaceQueryMetadata(scope, {files::WorkspaceQueryKind::Glob, "*.txt", {}}, paths));
    const auto* path = provider.panel->opened ? std::get_if<files::WorkspacePathMatch>(&*provider.panel->opened) : nullptr;
    require(path && path->relativeFile == line.relativeFile, "historical Glob result did not reach the mounted panel as a path");

    files::WorkspaceQueryResult matches;
    matches.matches.append({line, 2, 5});
    openHit(workspaceQueryMetadata(scope, {files::WorkspaceQueryKind::Regex, "pr..f", "*.txt"}, matches));
    const auto* regex = provider.panel->opened ? std::get_if<files::WorkspaceRegexMatch>(&*provider.panel->opened) : nullptr;
    require(regex && regex->match.relativeFile == line.relativeFile && regex->match.sha256 == digest &&
            regex->column == 2 && regex->length == 5, "historical Regex target lost its verified range at the mount boundary");
}

void scheduledWorkflowReviewFlow()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    auto* open = item<QPushButton>(view, "loomAiScheduledWorkflows");
    view.setScheduledWorkflowAvailable(true);
    require(open->isHidden(), "scheduled workflow action escaped an existing conversation");

    const QVector<SessionSummary> sessions{{"origin", "Origin"}, {"other", "Other"}};
    view.setSessions(sessions, "origin");
    QString opened, confirmed, cancelled;
    QVector<ScheduledWorkflowDraft> drafts;
    QObject calls;
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowsRequested, &calls,
                     [&](const QString& conversation) { opened = conversation; });
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowReviewRequested, &calls,
        [&](const QString& conversation, const ScheduledWorkflowDraft& draft) {
            require(conversation == "origin", "scheduled draft escaped its owner");
            drafts.append(draft);
        });
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowConfirmRequested, &calls,
        [&](const QString& conversation, const QString& id) { confirmed += conversation + "/" + id; });
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowCancelRequested, &calls,
        [&](const QString& conversation, const QString& id) { cancelled += conversation + "/" + id; });

    open->click();
    auto* dialog = item<QDialog>(view, "loomAiScheduledWorkflowDialog");
    require(dialog->isVisible() && opened == "origin", "schedule dialog did not bind its conversation");
    view.showScheduledWorkflows("other", {{"foreign", "foreign.md", "foreign-model", "scheduled", 1, true}});
    auto* rows = item<QListWidget>(*dialog, "loomAiScheduledWorkflowRows");
    require(rows->count() == 0, "schedule list rendered another conversation");
    view.showScheduledWorkflows("origin", {{"done", "done.md", "local-model", "completed", 1, false},
                                          {"scheduled", "selected.md", "local-model", "waiting", 2, true}});
    auto* cancel = item<QPushButton>(*dialog, "loomAiScheduledWorkflowCancel");
    require(rows->count() == 2 && !cancel->isEnabled(), "a terminal schedule remained cancellable");
    rows->setCurrentRow(1);
    cancel->click();
    require(cancelled == "origin/scheduled", "cancel did not use the selected appointment identity");

    item<QPushButton>(*dialog, "loomAiScheduledWorkflowChoose")->click();
    auto* picker = item<QFileDialog>(*dialog, "loomAiScheduledWorkflowPicker");
    require(QMetaObject::invokeMethod(picker, "fileSelected", Q_ARG(QString, QStringLiteral("C:/fixture/selected.md"))),
            "could not provide the isolated selected path");
    picker->reject();
    auto* prompt = item<QPlainTextEdit>(*dialog, "loomAiScheduledWorkflowPrompt");
    auto* request = item<QPushButton>(*dialog, "loomAiScheduledWorkflowReviewButton");
    const auto due = QDateTime::currentDateTime().addSecs(30);
    const auto expires = due.addSecs(200);
    item<QDateTimeEdit>(*dialog, "loomAiScheduledWorkflowDue")->setDateTime(due);
    item<QDateTimeEdit>(*dialog, "loomAiScheduledWorkflowExpires")->setDateTime(expires);
    prompt->setPlainText("first instruction");
    request->click();
    require(drafts.size() == 1 && !request->isEnabled() && confirmed.isEmpty(), "draft published permission before review");
    prompt->setPlainText("approved instruction");
    request->click();
    require(drafts.size() == 2 && drafts.front().requestId != drafts.back().requestId &&
            drafts.back().path == "C:/fixture/selected.md" && drafts.back().prompt == "approved instruction" &&
            drafts.back().dueAtUtcMs == due.toMSecsSinceEpoch() && drafts.back().expiresAtUtcMs == expires.toMSecsSinceEpoch(),
            "new draft lost its exact file, instruction or timing");
    const auto settings = ModelSettings{};
    ScheduledWorkflowReview review{"grant", "selected.md", "approved instruction", settings.model, settings.endpoint,
                                   QString(64, 'a'), "source preview", due.toMSecsSinceEpoch(), expires.toMSecsSinceEpoch(),
                                   drafts.front().requestId};
    view.showScheduledWorkflowReview("origin", review);
    require(!view.findChild<QDialog*>("loomAiScheduledWorkflowReviewDialog"), "stale preparation reopened a review for another draft");
    review.requestId = drafts.back().requestId;
    view.showScheduledWorkflowReview("origin", review);
    auto* approval = item<QDialog>(view, "loomAiScheduledWorkflowReviewDialog");
    require(approval->isVisible() && confirmed.isEmpty() &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewMaterial")->text() == "selected.md" &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewSha256")->text() == review.sha256 &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewModel")->text() == settings.model &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewEndpoint")->text() == settings.endpoint &&
            item<QPlainTextEdit>(*approval, "loomAiScheduledWorkflowReviewPrompt")->toPlainText() == review.prompt &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewDue")->text().contains(due.toUTC().toString(Qt::ISODateWithMs)) &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewExpires")->text().contains(expires.toUTC().toString(Qt::ISODateWithMs)),
            "confirmation did not expose the exact scope");
    auto* confirm = item<QPushButton>(*approval, "loomAiScheduledWorkflowConfirm");
    confirm->click();
    confirm->click();
    require(confirmed == "origin/grant", "confirmation did not commit exactly one reviewed identity");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    request->click();
    require(drafts.size() == 3, "the next authorized draft could not request a review");
    review.id = "withdrawn-grant";
    review.requestId = drafts.back().requestId;
    view.showScheduledWorkflowReview("origin", review);
    auto* obsolete = item<QDialog>(view, "loomAiScheduledWorkflowReviewDialog");
    auto* obsoleteConfirm = item<QPushButton>(*obsolete, "loomAiScheduledWorkflowConfirm");
    view.setScheduledWorkflowAccess(true, false);
    require(open->isVisible() && dialog->isVisible() && !obsolete->isVisible() && !request->isEnabled() &&
            !prompt->isEnabled() && !item<QPushButton>(*dialog, "loomAiScheduledWorkflowChoose")->isEnabled() &&
            cancel->isEnabled(), "losing creation capability also retired existing appointment management");
    obsoleteConfirm->click();
    request->click();
    require(confirmed == "origin/grant" && drafts.size() == 3, "creation remained possible after losing service capability");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.showScheduledWorkflowReview("origin", review);
    require(!view.findChild<QDialog*>("loomAiScheduledWorkflowReviewDialog"), "retired review reopened when its response arrived late");
    cancel->click();
    require(cancelled == "origin/scheduledorigin/scheduled", "a pending appointment could not be cancelled without creation");

    view.setScheduledWorkflowAccess(true, true);
    require(request->isEnabled(), "returning service capability did not restore drafting");
    view.setModelSettings({QStringLiteral("replay"), {}, {}, false});
    require(open->isVisible() && dialog->isVisible() && !request->isEnabled() && cancel->isEnabled(),
            "switching to Replay disabled management or kept creation enabled");
    view.setSessions(sessions, "other");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!view.findChild<QDialog*>("loomAiScheduledWorkflowDialog"), "switching conversations left the original schedule dialog open");
}


void delegatedReviewScope()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    view.setSessions({{"parent", "Original conversation"}}, "parent");
    Message review{Message::Kind::Assistant, "First review"};
    review.runId = "run";
    review.delegatedReviewChildId = "child";
    view.setTranscript({review});
    int requests = 0;
    QObject::connect(&view, &WorkbenchView::delegatedReviewRequested, &view,
                    [&](const QString& conversation, const QString& run, const QString& childId) {
        require(conversation == "parent" && run == "run" && childId == "child", "delegated review tuple changed");
        ++requests;
        view.showDelegatedReview(conversation, run, childId, "Review this text", review.text, "fixture", false);
    });
    item<QPushButton>(view, "loomAiOpenDelegatedReview")->click();
    QPointer<QWidget> child = item<QWidget>(view, "loomAiDelegatedReview");
    item<QPushButton>(*child, "loomAiExportDelegatedReview")->click();
    QPointer<QDialog> preview = item<QDialog>(*child, "loomAiReportPreview");

    view.setHistoryLoading(true);
    require(child->isVisible() && preview->isVisible(), "refresh dismissed the selected delegated report");
    require(!item<QPushButton>(view, "loomAiOpenDelegatedReview")->isEnabled(), "loading left stale entries actionable");
    Message later{Message::Kind::Assistant, "A later reply"};
    view.setTranscript({review, later});
    view.setHistoryLoading(false);
    require(child->isVisible() && preview->isVisible() && requests == 1,
            "an unchanged review disappeared after its transcript refreshed");

    view.setWorkspaces({{"elsewhere", "Another workspace"}}, "elsewhere", false);
    require((!child || !child->isVisible()) && (!preview || !preview->isVisible()),
            "switching workspace left the child or its export open");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.showDelegatedReview("parent", "run", "child", "Late prompt", "Late report", "fixture", false);
    require(!child && !view.findChild<QWidget*>("loomAiDelegatedReview"), "late review recreated a dismissed child");
}

void workspaceDirectoryDraft()
{
    WorkbenchView view;
    view.resize(900, 640);
    view.show();
    view.activateWindow();
    const QVector<SessionSummary> sessions{{"one", "One"}, {"two", "Two"}};
    view.setSessions(sessions, "one");
    const files::WorkspaceRoot root{"C:/project-a", "identity-a"};
    view.setFileScope("project-a", root, true);
    auto* prompt = item<QPlainTextEdit>(view, "loomAiPrompt");
    auto* menu = item<QListWidget>(view, "loomAiComposerMenu");
    auto* send = item<QPushButton>(view, "loomAiSend");
    prompt->setFocus();
    QApplication::processEvents();
    QObject::connect(&view, &WorkbenchView::directoryCandidatesRequested, &view,
                    [&](quint64 request, const QString& workspace, const files::WorkspaceRoot& actual, const QString& parent) {
        require(workspace == "project-a" && actual.path == root.path && actual.identity == root.identity && parent.isEmpty(),
                "directory completion uses the current registered root");
        QTimer::singleShot(0, &view, [&view, request] { view.setDirectoryCandidates(request, {"reports 2026"}); });
    });
    prompt->insertPlainText("Inspect @rep");
    QApplication::processEvents();
    require(menu->isVisible() && menu->count() == 1, "matching directory appears in its own completion row");
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(prompt, &enter);
    require(prompt->toPlainText().trimmed() == "Inspect @\"reports 2026/\"" && prompt->extraSelections().size() == 1,
            "selected directory is canonical text and highlighted in the draft");

    prompt->moveCursor(QTextCursor::Start);
    prompt->insertPlainText("Please ");
    view.setSessions(sessions, "two");
    require(prompt->toPlainText().isEmpty() && prompt->extraSelections().isEmpty(), "another draft carries no selected directory");
    view.setSessions(sessions, "one");
    require(prompt->toPlainText().trimmed() == "Please Inspect @\"reports 2026/\"" && prompt->extraSelections().size() == 1,
            "restoring the draft restores the shifted occurrence");

    QString submission;
    QObject::connect(&view, &WorkbenchView::sendRequested, &view,
                    [&](const QString&, const QString&, bool, bool, const QString& id) { submission = id; });
    view.setFileScope("project-b", {"C:/project-b", "identity-b"}, true);
    send->click();
    const auto selected = view.submittedDirectories("one", submission);
    require(selected.size() == 1 && selected.first().workspace == "project-a" &&
            selected.first().root.identity == root.identity && selected.first().relative == "reports 2026",
            "switching scope never rebinds a selected reference to the new root");
    view.rejectSend("one", submission);
    auto cursor = prompt->textCursor();
    cursor.setPosition(prompt->toPlainText().indexOf('@') + 3);
    cursor.deleteChar();
    require(prompt->extraSelections().isEmpty(), "editing a selected occurrence releases its binding");
    send->click();
    require(view.submittedDirectories("one", submission).isEmpty(), "manually edited text is not a discovered reference");
}

void delegatedReviewNavigation()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    view.setModelSettings({"replay", {}, {}, false});
    const QVector<SessionSummary> sessions{{"parent", "Original conversation"}, {"other", "Another conversation"}};
    view.setSessions(sessions, "parent");
    Message earlier{Message::Kind::Assistant, "Earlier answer"};
    earlier.runId = "earlier";
    Message first{Message::Kind::Assistant, "First delegated report"};
    first.runId = "review-a";
    first.delegatedReviewChildId = "child-a";
    Message second{Message::Kind::Assistant, "Second delegated report"};
    second.runId = "review-b";
    second.delegatedReviewChildId = "child-b";
    view.setTranscript({earlier, first, second});
    auto* prompt = item<QPlainTextEdit>(view, "loomAiPrompt");
    auto* send = item<QPushButton>(view, "loomAiSend");
    auto* outline = item<QComboBox>(view, "loomAiOutline");
    auto* query = item<QLineEdit>(view, "loomAiTranscriptFind");
    prompt->setPlainText("My unsent parent draft");
    view.revealHistoryHit("parent", earlier.runId, true);
    query->setText("Earlier");
    require(outline->currentData().toString() == earlier.runId, "fixture must start positioned at the ordinary answer");
    QStringList opened;
    int submitted = 0;
    QObject::connect(&view, &WorkbenchView::sendRequested, &view, [&] { ++submitted; });
    QObject::connect(&view, &WorkbenchView::delegatedReviewRequested, &view,
                    [&](const QString& conversation, const QString& run, const QString& childId) {
        const auto& expected = run == first.runId ? first : second;
        require(conversation == "parent" && run == expected.runId && childId == expected.delegatedReviewChildId,
                "selected child must be opened by parent/run/child identity");
        opened.append(run);
        view.showDelegatedReview(conversation, run, childId, "Review this text", expected.text, "fixture", false);
    });

    item<QPushButton>(view, "loomAiOpenDelegatedReview")->click();
    QPointer<QWidget> firstPage = item<QWidget>(view, "loomAiDelegatedReview");
    require(firstPage->isVisible() && !firstPage->isWindow() && !prompt->isVisible() && !send->isVisible(),
            "a child occupies the parent chat area and hides its composer");
    send->click();
    require(submitted == 0, "a read-only child cannot submit the hidden parent draft");

    auto* siblingCatalog = item<QPushButton>(*firstPage, "loomAiChildSessionCatalogButton");
    require(siblingCatalog->width() >= siblingCatalog->sizeHint().width(), "the initial child header fits its catalog label");
    siblingCatalog->click();
    auto* catalog = item<QMenu>(view, "loomAiDelegatedReviewCatalog");
    require(catalog->isVisible() && catalog->actions().size() == 2, "the child header exposes its parent's two reviews");
    catalog->actions().at(1)->trigger();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!firstPage || !firstPage->isVisible(), "switching children retires the previous child");
    auto* secondPage = item<QWidget>(view, "loomAiDelegatedReview");
    require(secondPage->isVisible() && item<QTextBrowser>(*secondPage, "loomAiDelegatedReviewReport")->toPlainText() == second.text,
            "the sibling menu presents the exact other review");
    item<QPushButton>(*secondPage, "loomAiReturnFromDelegatedReview")->click();
    require(prompt->isVisible() && prompt->toPlainText() == "My unsent parent draft" && query->text() == "Earlier",
            "parent draft and search survive both child selections");
    require(outline->currentData().toString() == second.runId && opened == QStringList{first.runId, second.runId},
            "return from a sibling targets its originating parent answer");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    item<QPushButton>(view, "loomAiDelegatedReviews")->click();
    require(catalog->isVisible() && catalog->actions().size() == 2, "the parent header exposes its child catalog");
    catalog->actions().at(0)->trigger();
    view.revealHistoryHit("parent", earlier.runId, true);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!view.findChild<QWidget*>("loomAiDelegatedReview") && outline->currentData().toString() == earlier.runId,
            "an explicit location in the same parent exits the active child first");
}

void teamResultNavigation()
{
    using Role = loom_ai::ports::TeamTextRole;
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    const QVector<SessionSummary> sessions{{"parent", "Original conversation"}, {"other", "Another conversation"}};
    view.setSessions(sessions, "parent");
    Message earlier{Message::Kind::Assistant, "Earlier answer"};
    earlier.runId = "earlier";
    Message partial{Message::Kind::Assistant, "Partial team report"};
    partial.runId = "team-partial";
    partial.teamResults = {{"review-partial", Role::Reviewer}, {"summary-partial", Role::Summarizer}};
    Message failed{Message::Kind::System, "Team failed"};
    failed.runId = "team-failed";
    failed.teamResults = {{"review-failed", Role::Reviewer}, {"summary-failed", Role::Summarizer}};
    view.setTranscript({earlier, partial, failed});
    view.revealHistoryHit("parent", earlier.runId, true);
    auto* outline = item<QComboBox>(view, "loomAiOutline");
    QStringList opened;
    QObject::connect(&view, &WorkbenchView::delegatedReviewRequested, &view,
                    [&](const QString& conversation, const QString& run, const QString& child) {
        require(conversation == "parent", "team result request escaped its original conversation");
        opened.append(run + '/' + child);
    });

    const auto roleButtons = view.findChildren<QPushButton*>(QStringLiteral("loomAiOpenTeamResult"));
    require(roleButtons.size() == 4, "terminal Assistant and System rows did not expose both roles");
    roleButtons.at(0)->click();
    require(opened == QStringList{"team-partial/review-partial"}, "original answer did not request its exact role");
    view.showTeamResult("parent", "team-partial", "review-partial", Role::Reviewer, "Exact question", "**Saved review**",
                        "fixture", "completed", {});
    QPointer<QWidget> review = item<QWidget>(view, "loomAiTeamResult");
    auto* input = item<QPlainTextEdit>(*review, "loomAiTeamResultPrompt");
    require(!review->isWindow() && review->isVisible() && input->isReadOnly() && input->toPlainText() == "Exact question" &&
            item<QTextBrowser>(*review, "loomAiTeamResultReport")->toPlainText() == "Saved review" &&
            item<QLabel>(*review, "loomAiTeamResultStatus")->text().contains(QStringLiteral("已完成")),
            "completed role was not rendered in its read-only child");

    item<QPushButton>(*review, "loomAiChildSessionCatalogButton")->click();
    auto* catalog = item<QMenu>(view, "loomAiDelegatedReviewCatalog");
    require(catalog->actions().size() == 4 && catalog->actions().at(0)->isChecked(), "team roles missing from the child directory");
    catalog->actions().at(1)->trigger();
    require(opened.constLast() == "team-partial/summary-partial", "sibling points outside the original team Run");
    view.showTeamResult("parent", "team-partial", "summary-partial", Role::Reviewer, "Wrong role", "Wrong report",
                        "fixture", "completed", {});
    view.rejectTeamResult("parent", "team-partial", "review-partial");
    require(review->isVisible(), "mismatched role or unrelated rejection disturbed the selected report");
    view.showTeamResult("parent", "team-partial", "summary-partial", Role::Summarizer, "Exact question", {},
                        "fixture", "cancelled", {});
    auto* summary = item<QWidget>(view, "loomAiTeamResult");
    require(summary != review && item<QLabel>(*summary, "loomAiTeamResultStatus")->text().contains(QStringLiteral("已取消")) &&
            !summary->findChild<QTextBrowser*>("loomAiTeamResultReport") && !summary->findChild<QPushButton*>("loomAiExportTeamResult"),
            "cancelled sibling manufactured a report or did not show its own terminal state");
    item<QPushButton>(*summary, "loomAiReturnFromDelegatedReview")->click();
    require(outline->currentData().toString() == partial.runId, "return from sibling did not locate the original answer");

    item<QPushButton>(view, "loomAiDelegatedReviews")->click();
    catalog->actions().at(2)->trigger();
    require(opened.constLast() == "team-failed/review-failed", "parent directory lost the all-failed team's identity");
    view.setHistoryLoading(true);
    view.setHistoryLoading(false);
    view.showTeamResult("parent", "team-failed", "review-failed", Role::Reviewer, "Exact failed question", {},
                        "fixture", "failed", "refused");
    require(!view.findChild<QWidget*>("loomAiTeamResult"), "a pending lookup survived a history refresh");
    item<QPushButton>(view, "loomAiDelegatedReviews")->click();
    catalog->actions().at(2)->trigger();
    view.showTeamResult("parent", "team-failed", "review-failed", Role::Reviewer, "Exact failed question", {},
                        "fixture", "failed", "refused");
    const auto* failedPage = item<QWidget>(view, "loomAiTeamResult");
    require(item<QLabel>(*failedPage, "loomAiTeamResultStatus")->text().contains(QStringLiteral("失败")) &&
            item<QLabel>(*failedPage, "loomAiTeamResultError")->text().contains(QStringLiteral("拒绝")),
            "failed role lost its stored error category");
    item<QPushButton>(*failedPage, "loomAiReturnFromDelegatedReview")->click();
    require(outline->currentData().toString() == failed.runId, "return from a failed role did not locate its parent row");

    item<QPushButton>(view, "loomAiDelegatedReviews")->click();
    catalog->actions().at(0)->trigger();
    view.setSessions(sessions, "other");
    view.showTeamResult("parent", "team-partial", "review-partial", Role::Reviewer, "Exact question", "Late report",
                        "fixture", "completed", {});
    require(!view.findChild<QWidget*>("loomAiTeamResult") && !item<QPushButton>(view, "loomAiDelegatedReviews")->isVisible(),
            "late team result remained accessible from another conversation");
}

void liveTeamResultNavigation()
{
    using Role = loom_ai::ports::TeamTextRole;
    using Status = loom_ai::ports::WorkflowStatus;
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    const QVector<SessionSummary> sessions{{"parent", "Team parent"}, {"other", "Other conversation"}};
    view.setSessions(sessions, "parent");
    const QString run = "team-live";
    Message prompt{Message::Kind::User, "Original team question"};
    prompt.runId = run;
    prompt.teamResults = {{"review", Role::Reviewer}, {"summary", Role::Summarizer}};
    view.setTranscript({prompt});
    const auto buttons = view.findChildren<QPushButton*>(QStringLiteral("loomAiOpenTeamResult"));
    require(buttons.size() == 2, "the original running question did not expose both roles");
    const QVector<TeamRoleProgress> running{{"review", "Reviewer A", Status::Running}, {"summary", "Summary B", Status::Pending}};
    view.setTeamProgress("parent", run, running);
    require(buttons.at(0)->text().contains(QStringLiteral("运行中")) && buttons.at(1)->text().contains(QStringLiteral("等待认领")),
            "parent controls did not display separate role states");
    buttons.at(0)->click();
    view.showTeamProgress("parent", run, "review", Role::Reviewer, prompt.text, "fixture");
    auto* child = item<QWidget>(view, "loomAiTeamResult");
    auto* member = item<QLabel>(*child, "loomAiTeamResultMember");
    auto* status = item<QLabel>(*child, "loomAiTeamResultStatus");
    require(view.selectedTeamResult() && !view.selectedTeamResult()->saved && member->text().contains("Reviewer A") &&
            status->text().contains(QStringLiteral("运行中")) && !child->findChild<QTextBrowser*>("loomAiTeamResultReport"),
            "the live child did not separate member/progress from saved output");
    view.setTeamProgress("other", run, {{"review", "Wrong reviewer", Status::Failed}, {"summary", "Wrong summary", Status::Failed}});
    require(member->text().contains("Reviewer A") && status->text().contains(QStringLiteral("运行中")),
            "a different conversation replaced the current team's progress");
    view.setTeamProgress("parent", run, {{"review", "Reviewer A", Status::Completed}, {"foreign", "Wrong summary", Status::Failed}});
    require(status->text().contains(QStringLiteral("运行中")), "a mismatched sibling changed the selected role's progress");
    view.setTeamProgress("parent", run, {{"review", "Reviewer A", Status::Running}, {"summary", "Summary B", Status::Completed}});
    require(view.findChild<QWidget*>("loomAiTeamResult") == child && buttons.at(1)->text().contains(QStringLiteral("已完成")),
            "asymmetric progress did not update in place");
    item<QPushButton>(*child, "loomAiReturnFromDelegatedReview")->click();
    auto* outline = item<QComboBox>(view, "loomAiOutline");
    require(outline->currentData().toString() == "question-" + run, "a live role did not return to its original question");

    buttons.at(0)->click();
    view.showTeamProgress("parent", run, "review", Role::Reviewer, prompt.text, "fixture");
    child = item<QWidget>(view, "loomAiTeamResult");
    Message answer{Message::Kind::Assistant, "Original team answer"};
    answer.runId = run;
    answer.teamResults = prompt.teamResults;
    prompt.teamResults.clear();
    view.setHistoryLoading(true);
    view.setTranscript({prompt, answer});
    view.setHistoryLoading(false);
    view.showTeamResult("parent", run, "review", Role::Reviewer, prompt.text, {}, "fixture", "interrupted", {});
    view.setTeamProgress("parent", run, {{"review", "Reviewer A", Status::Cancelled}, {"summary", "Summary B", Status::Completed}});
    require(view.findChild<QWidget*>("loomAiTeamResult") == child && view.selectedTeamResult() && view.selectedTeamResult()->saved &&
            item<QLabel>(*child, "loomAiTeamResultStatus")->text().contains(QStringLiteral("已中断")),
            "the sealed role did not keep its page or its stored outcome after the receipt arrived");
    item<QPushButton>(*child, "loomAiChildSessionCatalogButton")->click();
    auto* catalog = item<QMenu>(view, "loomAiDelegatedReviewCatalog");
    require(catalog->actions().size() == 2 && !catalog->actions().front()->text().contains(QStringLiteral("已取消")),
            "the terminal catalog advertised a conflicting receipt outcome");
    catalog->close();
    view.setTeamProgress("parent", run, {});
    require(item<QLabel>(*child, "loomAiTeamResultMember")->isHidden() &&
            item<QLabel>(*child, "loomAiTeamResultStatus")->text().contains(QStringLiteral("已中断")),
            "detachment erased a saved role state or retained its member");
    item<QPushButton>(*child, "loomAiReturnFromDelegatedReview")->click();
    require(outline->currentData().toString() == run, "return after settlement did not switch to the original answer");
    const auto finalButtons = view.findChildren<QPushButton*>(QStringLiteral("loomAiOpenTeamResult"));
    require(finalButtons.size() == 2 && finalButtons.front()->text() == QStringLiteral("文字审阅"),
            "a terminal answer retained the active board badge");
}

void conversationDeliverablesFlow()
{
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    view.activateWindow();
    const QVector<WorkspaceSummary> workspaces{{"project", "Project"}, {"other", "Other"}};
    const QVector<SessionSummary> sessions{{"first", "First"}, {"second", "Second"}};
    view.setWorkspaces(workspaces, "project", false);
    view.setSessions(sessions, "first");

    Message ordinary{Message::Kind::Assistant, "# Plan-like ordinary reply"};
    ordinary.runId = "ordinary";
    view.setTranscript({ordinary}, "# Uncommitted report");
    auto* button = item<QPushButton>(view, "loomAiDeliverables");
    require(button->isHidden(), "ordinary answers and the streaming draft should not open the deliverables directory");

    Message plan{Message::Kind::Assistant, "# Project steps"};
    plan.runId = "plan-run";
    plan.deliverable = DeliverableKind::Plan;
    Message summary{Message::Kind::Assistant, "# Material findings", {}, {{"notes.md", "PRIVATE SNAPSHOT", "M123"}}};
    summary.runId = "summary-run";
    summary.deliverable = DeliverableKind::MaterialSummary;
    Message question{Message::Kind::User, "Summarize the project notes"};
    question.runId = summary.runId;
    QVector<Message> transcript{ordinary};
    for (int i = 0; i < 28; ++i) {
        Message previous{Message::Kind::User, QStringLiteral("Earlier question %1").arg(i)};
        previous.runId = QStringLiteral("previous-%1").arg(i);
        transcript.append(previous);
    }
    transcript.append({plan, question, summary});
    view.setTranscript(transcript);
    for (int i = 0; i < 3; ++i) QApplication::processEvents();

    auto openDirectory = [&] {
        require(button->isVisible() && button->isEnabled(), "committed deliverables should make the directory available");
        button->click();
        return QPointer<QDialog>{item<QDialog>(view, "loomAiDeliverablesDialog")};
    };
    auto previewSelection = [](QDialog& directory) {
        item<QPushButton>(directory, "loomAiPreviewDeliverable")->click();
        return QPointer<QDialog>{item<QDialog>(directory, "loomAiReportPreview")};
    };
    auto requireClosed = [](const QPointer<QDialog>& directory, const QPointer<QDialog>& preview) {
        require((!directory || !directory->isVisible()) && (!preview || !preview->isVisible()),
                "old scope left the deliverables directory or preview open");
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };

    auto directory = openDirectory();
    auto* list = item<QListWidget>(*directory, "loomAiDeliverableList");
    require(list->count() == 2, "only the two typed deliverables should appear");
    bool sawPlan = false;
    for (int row = 0; row < list->count(); ++row) {
        const auto* entry = list->item(row);
        const auto run = entry->data(Qt::UserRole).toString();
        if (run == summary.runId) {
            require(entry->text().startsWith(QStringLiteral("资料摘要\n")), "material summary should have its own type label");
            list->setCurrentRow(row);
        } else {
            require(run == plan.runId && entry->text().startsWith(QStringLiteral("计划\n")),
                    "a Plan should have its own type label");
            sawPlan = true;
        }
    }
    require(sawPlan && list->currentItem() && list->currentItem()->data(Qt::UserRole).toString() == summary.runId,
            "the directory should include both the Plan and the material summary");
    auto preview = previewSelection(*directory);
    const auto* report = preview->findChild<QTextBrowser*>();
    require(report, "deliverable preview should contain the report");
    const auto previewText = report->toPlainText();
    require(previewText.contains("Material findings") && previewText.contains("notes.md") && previewText.contains("M123") &&
            !previewText.contains("PRIVATE SNAPSHOT"), "preview should show the selected report and its public citation");

    QTemporaryDir temp;
    require(temp.isValid(), "temporary deliverable export directory");
    const auto path = temp.filePath("summary.md");
    item<QPushButton>(*preview, "loomAiExport")->click();
    auto* picker = item<QFileDialog>(*preview, "loomAiExportPath");
    require(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
            "deliverable preview should use the Markdown export picker");
    picker->reject();
    QFile saved(path);
    require(saved.open(QIODevice::ReadOnly), "selected deliverable should export as Markdown");
    const auto markdown = QString::fromUtf8(saved.readAll());
    require(markdown.startsWith(summary.text) && markdown.contains("notes.md") && markdown.contains("M123") &&
            !markdown.contains("PRIVATE SNAPSHOT"), "export should include the selected report and public citation metadata");
    saved.close();
    preview->reject();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    auto* previewButton = item<QPushButton>(*directory, "loomAiPreviewDeliverable");
    auto* revealButton = item<QPushButton>(*directory, "loomAiRevealDeliverable");
    view.setHistoryLoading(true);
    require(directory->isVisible() && !button->isEnabled() && !previewButton->isEnabled() && !revealButton->isEnabled(),
            "same-session refresh should temporarily disable directory actions");
    auto reordered = transcript;
    reordered.move(reordered.size() - 3, reordered.size() - 1);
    view.setTranscript(reordered);
    view.setHistoryLoading(false);
    require(previewButton->isEnabled() && revealButton->isEnabled(), "refreshed deliverables should be actionable again");
    for (int i = 0; i < 3; ++i) QApplication::processEvents();
    auto* scroll = item<QScrollArea>(view, "loomAiTranscriptScroll");
    auto* scrollbar = scroll->verticalScrollBar();
    require(scrollbar->maximum() > 0, "the original answer should require scrolling");
    scrollbar->setValue(scrollbar->minimum());
    revealButton->click();
    requireClosed(directory, preview);
    require(item<QPushButton>(view, "loomAiFindToggle")->isChecked() &&
            item<QComboBox>(view, "loomAiOutline")->currentData().toString() == summary.runId,
            "jump should select the original answer of the chosen deliverable");
    QApplication::processEvents();
    bool reportInView = false;
    for (auto* body : scroll->findChildren<QTextBrowser*>()) {
        if (!body->toPlainText().contains("Material findings")) continue;
        const auto top = body->mapTo(scroll->viewport(), QPoint(0, 0));
        reportInView = scroll->viewport()->rect().intersects(QRect(top, body->size()));
        break;
    }
    require(reportInView, "jump should bring the original report into the transcript viewport");

    directory = openDirectory();
    preview = previewSelection(*directory);
    view.setSessions(sessions, "second");
    requireClosed(directory, preview);
    require(button->isHidden(), "a new session should not expose the previous transcript's deliverables");
    view.setSessions(sessions, "first");
    view.setTranscript(transcript);

    directory = openDirectory();
    preview = previewSelection(*directory);
    view.setWorkspaces(workspaces, "other", false);
    requireClosed(directory, preview);
    view.setWorkspaces(workspaces, "project", false);

    directory = openDirectory();
    preview = previewSelection(*directory);
    view.setHistoryRequired(true);
    requireClosed(directory, preview);
    require(button->isHidden(), "replacing history should make the previous directory unavailable");
}

void conversationStatisticsFlow()
{
    WorkbenchView view;
    view.show();
    const QVector<SessionSummary> sessions{{"first", "First"}, {"second", "Second"}};
    view.setSessions(sessions, "first");
    auto* button = item<QPushButton>(view, "loomAiConversationStatistics");
    auto available = [&] { return button->isVisible() && button->isEnabled(); };
    auto openStatistics = [&] {
        require(available(), "statistics should be available for the loaded conversation");
        button->click();
        return QPointer<QDialog>{item<QDialog>(view, "loomAiConversationStatisticsDialog")};
    };
    auto metric = [](const QDialog& dialog, const char* name) { return item<QLabel>(dialog, name)->text(); };
    auto requireTokens = [&](const QDialog& dialog, const QString& input, const QString& output, const QString& total) {
        require(metric(dialog, "loomAiStatisticsInputTokens") == input &&
                metric(dialog, "loomAiStatisticsOutputTokens") == output &&
                metric(dialog, "loomAiStatisticsTotalTokens") == total, "token counts differ from the selected conversation");
    };

    loom_ai::ConversationStatistics zeroTokens;
    zeroTokens.tasks = 4;
    zeroTokens.runs = 6;
    zeroTokens.completedRuns = 3;
    zeroTokens.usage.completedCalls = 5;
    zeroTokens.usage.reportedCalls = 2;
    view.setConversationStatistics("first", zeroTokens);
    auto dialog = openStatistics();
    require(metric(*dialog, "loomAiStatisticsTasks") == "4" && metric(*dialog, "loomAiStatisticsRuns") == "6" &&
            metric(*dialog, "loomAiStatisticsCompletedRuns") == "3", "task and run counts should be shown separately");
    require(metric(*dialog, "loomAiStatisticsCalls") == "5" && metric(*dialog, "loomAiStatisticsReportedCalls") == "2",
            "completed model calls and usage reports should be shown separately");
    requireTokens(*dialog, "0", "0", "0");

    view.setSessions(sessions, "second");
    require((!dialog || !dialog->isVisible()) && !available(), "switching sessions should retire previous statistics");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.setConversationStatistics("first", zeroTokens);
    require(!available(), "a late result for the previous session should not become available");

    loom_ai::ConversationStatistics unreported;
    unreported.tasks = 1;
    unreported.runs = 2;
    unreported.completedRuns = 2;
    unreported.usage.completedCalls = 2;
    view.setConversationStatistics("second", unreported);
    view.setConversationStatistics("first", zeroTokens);
    dialog = openStatistics();
    require(metric(*dialog, "loomAiStatisticsTasks") == "1" && metric(*dialog, "loomAiStatisticsCalls") == "2" &&
            metric(*dialog, "loomAiStatisticsReportedCalls") == "0", "stale statistics should not replace the active totals");
    const auto missing = QStringLiteral("未报告");
    requireTokens(*dialog, missing, missing, missing);

    view.setHistoryLoading(true);
    view.setConversationStatistics({}, {});
    require(!available() && dialog && dialog->isVisible(), "same-session loading should keep the current dialog open");
    const auto pending = QStringLiteral("—");
    requireTokens(*dialog, pending, pending, pending);
    require(metric(*dialog, "loomAiStatisticsTasks") == pending && metric(*dialog, "loomAiStatisticsCalls") == pending,
            "the open dialog should stop displaying previous totals during a refresh");
    view.setHistoryLoading(false);
    require(!available(), "statistics should remain unavailable until matching history arrives");
    auto refreshed = unreported;
    refreshed.usage.reportedCalls = 1;
    refreshed.usage.inputTokens = 9;
    refreshed.usage.outputTokens = 4;
    refreshed.usage.totalTokens = 13;
    view.setConversationStatistics("second", refreshed);
    view.setConversationStatistics("second", refreshed);
    require(available() && dialog && dialog->isVisible(), "reloading the active session should refresh its existing dialog");
    requireTokens(*dialog, "9", "4", "13");
    require(view.findChildren<QDialog*>("loomAiConversationStatisticsDialog").size() == 1,
            "reloading statistics should leave a single dialog with the new totals");
}

void conversationDiagnosticsFlow()
{
    WorkbenchView view;
    view.show();
    const QVector<SessionSummary> sessions{{"first", "First"}, {"second", "Second"}};
    view.setSessions(sessions, "first");
    view.setConversationStatistics("first", {});
    item<QPushButton>(view, "loomAiConversationStatistics")->click();
    auto* statistics = item<QDialog>(view, "loomAiConversationStatisticsDialog");
    auto* open = item<QPushButton>(*statistics, "loomAiOpenConversationDiagnostics");
    QString conversation, request;
    QObject owner;
    QObject::connect(&view, &WorkbenchView::conversationDiagnosticsRequested, &owner,
        [&](const QString& id, const QString& token) { conversation = id; request = token; });
    const auto openDiagnostic = [&] {
        require(open->isEnabled(), "diagnostics should be available for the active conversation");
        open->click();
        require(conversation == "first" && !request.isEmpty(), "diagnostics should request an exact conversation and token");
        return QPointer<QDialog>{item<QDialog>(*statistics, "loomAiConversationDiagnostics")};
    };
    const auto flushClosed = [] { QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); };

    const QJsonArray rows{QJsonObject{{"index", 1}, {"status", "completed"}, {"mode", "direct"}}};
    const QJsonDocument diagnostic(QJsonObject{{"schemaVersion", 1}, {"truncated", false}, {"runs", rows}});
    const QJsonDocument stale(QJsonObject{{"schemaVersion", 1}, {"truncated", true}, {"runs", QJsonArray{}}});
    auto dialog = openDiagnostic();
    const auto previousRequest = request;
    dialog->reject();
    flushClosed();
    dialog = openDiagnostic();
    require(request != previousRequest, "opening diagnostics again should create a fresh request");
    auto* preview = item<QPlainTextEdit>(*dialog, "loomAiConversationDiagnosticsJson");
    auto* exportButton = item<QPushButton>(*dialog, "loomAiExportConversationDiagnostics");
    auto* status = item<QLabel>(*dialog, "loomAiConversationDiagnosticsStatus");
    require(dialog->isVisible() && status->isVisible() && preview->isReadOnly() && !exportButton->isEnabled(),
            "loading diagnostics should display a read-only preview and keep export disabled");
    view.showConversationDiagnostics("first", previousRequest, stale);
    view.showConversationDiagnostics("second", request, stale);
    require(preview->toPlainText().isEmpty() && !exportButton->isEnabled(),
            "stale requests and mismatched conversations should not replace the diagnostic");
    view.showConversationDiagnostics("first", request, diagnostic);
    require(exportButton->isEnabled() && QJsonDocument::fromJson(preview->toPlainText().toUtf8()) == diagnostic,
            "the matching result should appear in the preview and enable export");

    QTemporaryDir temp;
    require(temp.isValid(), "diagnostic export fixture directory");
    const auto requestExport = [&] {
        exportButton->click();
        auto* picker = item<QFileDialog>(*dialog, "loomAiConversationDiagnosticsPath");
        require(picker->acceptMode() == QFileDialog::AcceptSave, "diagnostic export should require a save destination");
        return picker;
    };
    const auto select = [](QFileDialog& picker, const QString& path) {
        require(QMetaObject::invokeMethod(&picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
                "diagnostic export should receive the chosen destination");
    };
    const auto invalidPath = temp.filePath("missing/diagnostics.json");
    auto* invalid = requestExport();
    select(*invalid, invalidPath);
    require(status->isVisible() && status->text().contains(QStringLiteral("失败")) && !QFile::exists(invalidPath),
            "unwritable diagnostic destinations should leave export retryable");
    invalid->reject();
    flushClosed();

    auto* picker = requestExport();
    const auto validPath = temp.filePath("diagnostics.json");
    require(!QFile::exists(validPath), "opening the save dialog should leave the destination untouched");
    select(*picker, validPath);
    QFile saved(validPath);
    require(saved.open(QIODevice::ReadOnly) && saved.readAll() == diagnostic.toJson(QJsonDocument::Indented),
            "the chosen file should contain exactly the previewed diagnostic");
    saved.close();
    picker->reject();
    flushClosed();

    QPointer<QFileDialog> retiredPicker = requestExport();
    const auto retiredPath = temp.filePath("retired.json");
    view.setHistoryLoading(true);
    require(!dialog || !dialog->isVisible(), "a history reload should close the diagnostics dialog");
    require(!retiredPicker || !retiredPicker->isVisible(), "a history reload should close its save dialog");
    if (retiredPicker) select(*retiredPicker, retiredPath);
    require(!QFile::exists(retiredPath), "a retired picker must not save the previous snapshot");
    flushClosed();
    view.setHistoryLoading(false);
    view.setConversationStatistics("first", {});
    dialog = openDiagnostic();
    const auto oldSessionRequest = request;
    view.setSessions(sessions, "second");
    flushClosed();
    view.showConversationDiagnostics("first", oldSessionRequest, diagnostic);
    require(!dialog && !view.findChild<QDialog*>("loomAiConversationDiagnostics"),
            "changing conversations should retire the pending diagnostic");
}

void recurringWorkflowCalendarFlow()
{
    WorkbenchView view;
    view.resize(980, 690);
    view.show();
    view.setSessions({{"origin", "Original"}}, "origin");
    view.setScheduledWorkflowAccess(true, true, false);
    item<QPushButton>(view, "loomAiScheduledWorkflows")->click();
    auto* dialog = item<QDialog>(view, "loomAiScheduledWorkflowDialog");
    auto* kind = item<QComboBox>(*dialog, "loomAiScheduledWorkflowKind");
    auto* model = qobject_cast<QStandardItemModel*>(kind->model());
    auto* runs = item<QSpinBox>(*dialog, "loomAiScheduledWorkflowMaxRuns");
    auto* due = item<QDateTimeEdit>(*dialog, "loomAiScheduledWorkflowDue");
    auto* request = item<QPushButton>(*dialog, "loomAiScheduledWorkflowReviewButton");
    require(kind->currentData() == "fixed" && due->isVisible() && !runs->isVisible() &&
            model && !model->item(kind->findData("cron"))->isEnabled(),
            "legacy Harness did not retain the original Once draft");

    QObject calls;
    QVector<ScheduledWorkflowDraft> drafts;
    QStringList cancelled;
    QString confirmed;
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowReviewRequested, &calls,
        [&](const QString& session, const ScheduledWorkflowDraft& draft) {
            require(session == "origin", "recurring draft lost its conversation");
            drafts.append(draft);
        });
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowConfirmRequested, &calls,
        [&](const QString& session, const QString& id) { confirmed += session + "/" + id; });
    QObject::connect(&view, &WorkbenchView::scheduledWorkflowCancelRequested, &calls,
        [&](const QString& session, const QString& id) { cancelled.append(session + "/" + id); });

    view.setScheduledWorkflowAccess(true, true, true);
    item<QPushButton>(*dialog, "loomAiScheduledWorkflowChoose")->click();
    auto* picker = item<QFileDialog>(*dialog, "loomAiScheduledWorkflowPicker");
    require(QMetaObject::invokeMethod(picker, "fileSelected", Q_ARG(QString, QStringLiteral("C:/fixture/periodic.md"))),
            "could not choose the isolated scheduled file");
    picker->reject();
    item<QPlainTextEdit>(*dialog, "loomAiScheduledWorkflowPrompt")->setPlainText("periodic instruction");
    const auto expires = QDateTime::currentDateTime().addSecs(7200);
    item<QDateTimeEdit>(*dialog, "loomAiScheduledWorkflowExpires")->setDateTime(expires);

    using loom_ai::ports::ReminderCalendarKind;
    kind->setCurrentIndex(kind->findData("daily"));
    auto* zone = item<QComboBox>(*dialog, "loomAiScheduledWorkflowZone");
    zone->setCurrentText("America/New_York");
    item<QTimeEdit>(*dialog, "loomAiScheduledWorkflowClock")->setTime(QTime(9, 5));
    require(!due->isVisible() && runs->isVisible() && runs->value() == 2, "recurring draft lost its default limit");
    runs->setValue(3);
    request->click();
    require(drafts.size() == 1 && drafts.back().rule && drafts.back().rule->kind == ReminderCalendarKind::Daily &&
            drafts.back().rule->hour == 9 && drafts.back().rule->minute == 5 &&
            drafts.back().rule->timeZone == "America/New_York", "daily rule did not retain its local time and zone");

    kind->setCurrentIndex(kind->findData("weekly"));
    request->click();
    require(drafts.size() == 1, "weekly workflow accepted no weekdays");
    item<QCheckBox>(*dialog, "loomAiScheduledWorkflowDay2")->setChecked(true);
    item<QCheckBox>(*dialog, "loomAiScheduledWorkflowDay7")->setChecked(true);
    request->click();
    require(drafts.size() == 2 && drafts.back().rule && drafts.back().rule->kind == ReminderCalendarKind::Weekly &&
            drafts.back().rule->weekdays == 66, "weekly workflow changed the selected weekdays");

    kind->setCurrentIndex(kind->findData("cron"));
    auto* cron = item<QLineEdit>(*dialog, "loomAiScheduledWorkflowCron");
    cron->setText("*/5 9 *");
    request->click();
    require(drafts.size() == 2, "recurring workflow accepted incomplete Cron");
    cron->setText("*/5 9-17 * * 1-5");
    request->click();
    require(drafts.size() == 3 && drafts.back().rule && drafts.back().rule->kind == ReminderCalendarKind::Cron &&
            drafts.back().rule->expression == cron->text() && drafts.back().dueAtUtcMs == 0 &&
            drafts.back().expiresAtUtcMs == expires.toMSecsSinceEpoch() && drafts.back().maxRuns == 3,
            "Cron workflow lost the exact rule, limit or expiry");

    const ModelSettings route;
    ScheduledWorkflowReview review{"recurring", "periodic.md", drafts.back().prompt, route.model, route.endpoint,
                                   QString(64, 'c'), {}, 0, expires.toMSecsSinceEpoch(), drafts.front().requestId,
                                   drafts.front().rule, drafts.front().maxRuns};
    view.showScheduledWorkflowReview("origin", review);
    require(!view.findChild<QDialog*>("loomAiScheduledWorkflowReviewDialog"), "late daily response replaced the Cron draft");
    review.requestId = drafts.back().requestId;
    review.rule = drafts.back().rule;
    review.maxRuns = drafts.back().maxRuns;
    view.showScheduledWorkflowReview("origin", review);
    auto* approval = item<QDialog>(view, "loomAiScheduledWorkflowReviewDialog");
    require(item<QLabel>(*approval, "loomAiScheduledWorkflowReviewRule")->text() == QStringLiteral("Cron */5 9-17 * * 1-5") &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewZone")->text() == "America/New_York" &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewMaxRuns")->text() == "3" &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewExpires")->text().contains(expires.toUTC().toString(Qt::ISODateWithMs)) &&
            item<QLabel>(*approval, "loomAiScheduledWorkflowReviewSha256")->text() == review.sha256 &&
            !approval->findChild<QLabel*>("loomAiScheduledWorkflowReviewDue"),
            "periodic grant review substituted timing, zone, digest or limit");

    auto* confirm = item<QPushButton>(*approval, "loomAiScheduledWorkflowConfirm");
    view.setScheduledWorkflowAccess(true, true, false);
    confirm->click();
    require(dialog->isVisible() && !approval->isVisible() && !request->isEnabled() && confirmed.isEmpty(),
            "losing recurring capability left the old grant confirmable");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    kind->setCurrentIndex(kind->findData("fixed"));
    require(request->isEnabled() && due->isVisible() && !runs->isVisible(), "Once creation did not survive losing recurring support");
    request->click();
    require(drafts.size() == 4 && !drafts.back().rule && drafts.back().maxRuns == 1 && drafts.back().dueAtUtcMs > 0,
            "Once inherited the periodic execution budget or rule");
    view.setScheduledWorkflowAccess(true, false, true);
    require(!request->isEnabled() && model->item(kind->findData("cron"))->isEnabled(),
            "losing Once support also disabled the independent calendar service");

    view.showScheduledWorkflows("origin", {{"once", "once.md", route.model, "waiting", 1, true},
        {"recurring", "periodic.md", route.model, "waiting", 0, true, review.rule, 3, 1}});
    auto* rows = item<QListWidget>(*dialog, "loomAiScheduledWorkflowRows");
    require(rows->count() == 2 && rows->item(1)->text().contains("America/New_York") &&
            rows->item(1)->text().contains(QStringLiteral("1/3 次")) && !rows->item(1)->text().contains("1970"),
            "mixed list hid the periodic rule, count or absence of a next occurrence");
    view.setScheduledWorkflowAccess(true, false, false);
    auto* cancel = item<QPushButton>(*dialog, "loomAiScheduledWorkflowCancel");
    rows->setCurrentRow(0);
    cancel->click();
    rows->setCurrentRow(1);
    cancel->click();
    require(cancelled == QStringList({"origin/once", "origin/recurring"}), "both schedule kinds must be cancellable with providers down");
}


void manualWorkflowFlow()
{
    namespace ports = loom_ai::ports;
    using Status = ports::WorkflowStatus;
    WorkbenchView view;
    view.resize(1000, 720);
    view.show();
    view.setHistoryRequired(false);
    view.setWorkspaces({{"group", "Group", {}}}, "group", false);
    view.setSessions({{"session", "Session", false, false, false, "group"}}, "session");
    view.setHistoryImageScope("session", "group", false);
    view.setTranscript({}, {});

    const ports::WorkflowTemplateDefinition definition{"requirements-coverage/v1", QStringLiteral("需求与方案对照审阅"),
        {{"requirements", QStringLiteral("需求")}, {"proposal", QStringLiteral("待审方案")}}};
    auto* launcher = item<QPushButton>(view, "loomAiWorkflowTemplates");
    auto* composer = item<QPlainTextEdit>(view, "loomAiPrompt");
    composer->setPlainText(QStringLiteral("独立的问答草稿"));
    require(!launcher->isVisible(), "workflow launch was advertised without a provider");
    view.setWorkflowTemplates({definition});
    QApplication::processEvents();
    require(launcher->isEnabled() && launcher->isVisible(), "workflow catalog did not enable the composer entry");

    QVector<ports::WorkflowTextField> submitted;
    int starts = 0;
    QObject::connect(&view, &WorkbenchView::workflowRequested, &view, [&](const QString& id, const auto& fields) {
        require(id == definition.id, "workflow form changed template identity");
        ++starts;
        submitted = fields;
    });
    launcher->click();
    auto* dialog = item<QDialog>(view, "loomAiWorkflowForm");
    auto* start = item<QPushButton>(*dialog, "loomAiWorkflowStart");
    auto* requirements = item<QPlainTextEdit>(*dialog, "loomAiWorkflowInput_requirements");
    auto* proposal = item<QPlainTextEdit>(*dialog, "loomAiWorkflowInput_proposal");
    require(requirements->accessibleName() != proposal->accessibleName() && !start->isEnabled(),
            "workflow form accepted absent inputs or mislabelled them");
    const auto source = QStringLiteral("支持导出 Markdown。\n保留原始格式。");
    const auto plan = QStringLiteral("增加 Markdown 下载按钮。\n") + QStringLiteral("保留各阶段的执行记录。\n").repeated(320);
    requirements->setPlainText(source);
    require(!start->isEnabled(), "workflow form accepted a missing proposal");
    proposal->setPlainText(QStringLiteral(" \n\t "));
    require(!start->isEnabled(), "workflow form accepted a blank proposal");
    proposal->setPlainText(plan);
    require(plan.size() > 3072 && start->isEnabled(), "workflow form still rejected valid long text");
    start->click();
    require(starts == 1 && submitted.size() == 2 && submitted.at(0).id == "requirements" && submitted.at(0).text == source &&
            submitted.at(1).id == "proposal" && submitted.at(1).text == plan, "workflow form did not preserve ordered field text");
    require(composer->toPlainText() == QStringLiteral("独立的问答草稿"), "workflow launch changed the ordinary draft");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    launcher->click();
    auto* staleForm = item<QDialog>(view, "loomAiWorkflowForm");
    item<QPlainTextEdit>(*staleForm, "loomAiWorkflowInput_requirements")->setPlainText(source);
    item<QPlainTextEdit>(*staleForm, "loomAiWorkflowInput_proposal")->setPlainText(plan);
    QPointer<QPushButton> stale = item<QPushButton>(*staleForm, "loomAiWorkflowStart");
    require(stale->isEnabled(), "second workflow form was not actionable before switching scope");
    view.setHistoryImageScope("session", "other", false);
    if (stale) stale->click();
    require(starts == 1, "workflow form remained actionable after workspace changed");
    view.setHistoryImageScope("session", "group", false);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    const ports::WorkflowRunIdentity identity{{"history", "session", "group", "task", "run"}, definition.id,
        ports::workflowInputDigest(definition.id, submitted), QByteArray(64, 'a')};
    Message card{Message::Kind::Tool, definition.label};
    card.runId = identity.owner.runId;
    card.workflow = WorkflowRunView{{identity, Status::Running,
        {{"extract-requirements", QStringLiteral("提取验收项"), Status::Running, {{"requirements-analyst", QStringLiteral("需求分析"), Status::Running}}},
         {"review-coverage", QStringLiteral("复核方案覆盖"), Status::Pending, {{"coverage-reviewer", QStringLiteral("覆盖复核"), Status::Pending}}},
         {"publish-report", QStringLiteral("生成审阅报告"), Status::Pending, {}}}, {}}, false, true};
    int cancellations = 0;
    int resumptions = 0;
    QObject::connect(&view, &WorkbenchView::workflowCancelRequested, &view, [&](const auto& emitted) {
        require(ports::sameWorkflowIdentity(emitted, identity), "workflow cancellation changed Run identity");
        ++cancellations;
    });
    QObject::connect(&view, &WorkbenchView::workflowResumeRequested, &view, [&](const auto& emitted) {
        require(ports::sameWorkflowIdentity(emitted, identity), "workflow resume changed Run identity");
        ++resumptions;
    });
    view.setTranscript({card}, {});
    auto* disclosure = item<QToolButton>(view, "loomAiWorkflowRunToggle");
    auto* phase = view.findChildren<QToolButton*>(QStringLiteral("loomAiWorkflowStageToggle")).constFirst();
    require(disclosure->isChecked() && phase->isChecked() &&
            item<QWidget>(view, "loomAiWorkflowMember")->property("workflowNodeId") == QStringLiteral("requirements-analyst"),
            "workflow did not open active phase and member hierarchy");
    disclosure->click();
    auto& stages = card.workflow->snapshot.stages;
    stages[0].status = stages[0].members[0].status = Status::Completed;
    stages[1].status = stages[1].members[0].status = Status::Running;
    view.setTranscript({card}, {});
    QApplication::processEvents();
    require(!item<QToolButton>(view, "loomAiWorkflowRunToggle")->isChecked(), "live update reset the user's disclosure selection");
    auto* cancel = item<QPushButton>(view, "loomAiWorkflowCancel");
    require(cancel->isVisible() && cancel->isEnabled(), "running workflow cancellation was not actionable");
    cancel->click();
    require(cancellations == 1, "running workflow did not deliver its cancel control");
    view.setHistoryImageScope("session", "other", false);
    cancel->click();
    require(cancellations == 1, "stale workflow cancellation was delivered after a workspace switch");
    view.setHistoryImageScope("session", "group", false);

    card.workflow->snapshot.status = stages[1].status = stages[1].members[0].status = Status::Interrupted;
    card.workflow->canResume = true;
    view.setTranscript({card}, {});
    QApplication::processEvents();
    require(item<QToolButton>(view, "loomAiWorkflowRunToggle")->isChecked(), "interrupted run was not expanded for review");
    auto* resume = item<QPushButton>(view, "loomAiWorkflowResume");
    resume->click();
    view.setWorkflowTemplates({});
    resume->click();
    require(resumptions == 1 && !launcher->isVisible(), "workflow resume remained enabled with the Agent missing");
    require(item<QPushButton>(view, "loomAiSend")->isEnabled(), "removing Agent disabled basic Q&A");
    item<QPushButton>(view, "loomAiWorkflowCancel")->click();
    require(cancellations == 2, "local cancellation was lost when the Agent became unavailable");

    card.workflow->snapshot.status = Status::Completed;
    card.workflow->canResume = false;
    card.workflow->canCancel = false;
    card.workflow->snapshot.report = QStringLiteral("# 需求覆盖报告");
    for (auto& stage : stages) {
        stage.status = Status::Completed;
        for (auto& member : stage.members) member.status = Status::Completed;
    }
    Message report{Message::Kind::Assistant, card.workflow->snapshot.report};
    report.runId = card.runId;
    report.deliverable = DeliverableKind::WorkflowReport;
    view.setTranscript({card, report}, {});
    QApplication::processEvents();
    require(!item<QToolButton>(view, "loomAiWorkflowRunToggle")->isChecked(), "completed workflow did not fold by default");
    item<QPushButton>(view, "loomAiReport")->click();
    auto* reportPreview = item<QDialog>(view, "loomAiReportPreview");
    require(reportPreview->isVisible() && item<QPushButton>(*reportPreview, "loomAiExport")->isEnabled(),
            "completed workflow report could not be previewed and exported without Agent");
    reportPreview->reject();
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    WorkbenchView view;
    view.resize(980, 660);
    view.show();
    composerFlow(view);
    directImageComposerFlow();
    historyImagePreviewFlow();
    overlappingSends(view);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    transcriptAndApproval(view);
    reportExport(view);
    catalogActions(view);
    sessionCatalogOrganization();
    sessionCatalogOrdering();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    modelSettingsFlow(view);
    presetFlow(view);
    historySearchScope(view);
    workspaceAgentSearch();
    workspaceAgentPatternResults();
    contributedBrowserLifecycle();
    contributedBrowserSearchResults();
    coldSearchPreviewHandoff();
    workspaceSearchArtifactResults();
    workspaceDirectoryDraft();
    delegatedReviewScope();
    delegatedReviewNavigation();
    teamResultNavigation();
    liveTeamResultNavigation();
    conversationDeliverablesFlow();
    conversationStatisticsFlow();
    conversationDiagnosticsFlow();
    scheduledWorkflowReviewFlow();
    recurringWorkflowCalendarFlow();
    manualWorkflowFlow();
    std::cout << "workbench interactions passed\n";
    return EXIT_SUCCESS;
}
