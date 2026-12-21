#include "attachment_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/workflow_session.hpp>
#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPlainTextEdit>
#include <QTemporaryDir>
#include <iostream>

namespace {
using namespace loom_ai::ports;

// Each case starts in a separate, unsaved conversation, before Agent is installed.
class Attachments {
public:
    explicit Attachments(InstalledHost& host)
        : page(host.chat()), sessions(host.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        verify(page && listener && !state.busy && state.turns.size() == 2 && !state.selectedId.isEmpty(),
               "expected the initial direct conversation");
        original = state.selectedId;
        model = state.turns.last().model;
        verify(!model.isEmpty() && state.turns.last().endpoint == endpoint, "expected the local test route");
        command(SessionAction::Select);
    }

    void finish()
    {
        verify(!state.busy && !state.selectedId.isEmpty() && state.selectedId != original,
               "attachment test did not use an isolated conversation");
        command(SessionAction::Archive, state.selectedId);
        command(SessionAction::Select, original);
        verify(state.selectedId == original && state.turns.size() == 2 && state.historyApproval.isEmpty(),
               "attachment test changed the original conversation");
    }

#ifdef LOOM_AI_TEST_HISTORY
    void history()
    {
        QTemporaryDir temp;
        verify(temp.isValid(), "cannot isolate document consent test");
        const QString name = "numbers.txt";
        QFile file(temp.filePath(name));
        const QByteArray bytes = "活动编号依次为 13764 和 95281。";
        verify(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size(),
               "cannot create the synthetic document");
        file.close();
        choose("/attach", "LoomAiDocumentPicker", file.fileName());
        send("按原顺序列出文档里的两个五位编号，只用逗号分隔。");
        review(false, name);
        click("LoomAiApprove");
        const auto first = reply(1, name);
        verify(first.contains("13764") && first.contains("95281"), "missing document codes");
        verify(file.remove(), "cannot remove the original document before reopening");
        reopen();
        send("上次回答中的两个五位编号是什么？按原顺序列出两个编号，只用逗号分隔。");
        rejectHistory();
        click("LoomAiSend");
        review(true);
        click("LoomAiApprove");
        const auto second = reply(2);
        verify(second.contains("13764") && second.contains("95281"), "approved history was not available");

        click("LoomAiMore");
        auto* menu = control<QMenu>("LoomAiActions");
        auto* action = menu->findChild<QAction*>("LoomAiAddExcerpt");
        verify(action && action->isEnabled(), "cannot quote the last reply");
        action->trigger();
        menu->close();
        auto* source = control<QPlainTextEdit>("LoomAiExcerptSource");
        verify(source->isReadOnly() && source->find("13764"), "cannot select the public excerpt");
        click("LoomAiUseExcerpt");
        send("原样列出本轮资料中的所有五位编号，除此之外不输出任何内容。");
        review(false, "所选回答节录");
        click("LoomAiApprove");
        const auto excerpt = reply(3);
        verify(excerpt.contains("13764") && !excerpt.contains("95281") && !state.turns.last().materialName.isEmpty(),
               "an unselected part of the reply was sent with the excerpt");
        send("如果能看到之前的编号就列出编号，否则只回复数字 29。");
        review(true);
        click("LoomAiCurrentOnly");
        const auto fresh = reply(4);
        verify(fresh.contains("29") && !fresh.contains("13764") && !fresh.contains("95281"),
               "current-only answer used the earlier document");
        std::cout << "Denied then granted text history, quoted only a selection and sent a current-only follow-up.\n" << std::flush;
    }
#endif

#ifdef LOOM_AI_TEST_IMAGES
    void images(InstalledHost& host)
    {
        const bool prior = imageSetting(true);
        QTemporaryDir temp;
        verify(temp.isValid(), "cannot isolate image test");
        const QString name = "sample.png";
        QFile file(temp.filePath(name));
        QImage pixels(448, 448, QImage::Format_RGB32);
        pixels.fill(Qt::white);
        {
            QPainter paint(&pixels);
            paint.setRenderHint(QPainter::Antialiasing);
            paint.setPen(Qt::NoPen);
            paint.setBrush(Qt::red);
            paint.drawEllipse(QRect(48, 48, 352, 352));
        }
        verify(file.open(QIODevice::ReadWrite | QIODevice::NewOnly) && pixels.save(&file, "PNG") && file.seek(0),
               "cannot create a synthetic image");
        const auto bytes = file.readAll();
        file.close();
        choose("/image", "LoomAiImagePicker", file.fileName());
        send("图片正中央是什么颜色？只回答一个颜色词。");
        review(false, name);
        click("LoomAiApprove");
        verify(red(reply(1, name)), "local model did not recognize the image colour");
        verify(file.remove(), "cannot remove the original image before reopening");
        reopen();
        const auto first = state.turns.first().runId;
        auto details = host.service<SessionDetailsPort>({sessionDetailsKey});
        const auto preview = std::make_shared<SessionImage>();
        settled(details.invoke([id = state.selectedId, first, preview](SessionDetailsPort& port) {
            return port.historyImage(id, first, preview);
        }));
        verify(preview->bytes == bytes && preview->name == name && preview->mime == "image/png" &&
               preview->approvedModel.isEmpty() && preview->approvedEndpoint.isEmpty(),
               "historical image changed or retained an old send grant");
        auto* resource = control<QAbstractButton>("LoomAiTurnResource");
        verify(resource->property("resourceType").toString() == "image", "no image resource in history");
        resource->click();
        verify(control<QDialog>("LoomAiHistoryImage")->grab().save("start-image-preview.png"), "cannot capture image preview");
        click("LoomAiReuseImage");
        send("图中的有色图形是什么形状？只回答图形的名称。");
        rejectHistory(name);
        click("LoomAiSend");
        review(true, name);
        click("LoomAiCurrentOnly");
        const auto shape = reply(2, name);
        verify((shape.contains("圆") || shape.contains("circle", Qt::CaseInsensitive)) && state.turns.last().runId != first,
               "local model did not recognize the reused image");
        send("第一次回答中的颜色是什么？只回答颜色。");
        review(true);
        click("LoomAiApprove");
        verify(red(reply(3)), "approved history did not include the first answer");
        verify(state.turns.last().materialName.isEmpty(), "text follow-up replayed an attachment");
        imageSetting(prior);
        std::cout << "Recognized a generated PNG, reauthorized its exact saved bytes and recalled the text answer.\n" << std::flush;
    }
#endif

private:
    void command(SessionAction action, const QString& id = {})
    {
        settled(sessions.invoke([request = SessionCommand{action, id, {}}](SessionPort& port) {
            return port.command(request);
        }));
    }

    void reopen()
    {
        const auto id = state.selectedId;
        command(SessionAction::Select);
        command(SessionAction::Select, id);
        verify(state.turns.size() == 1 && !state.historyApproval.isEmpty(), "missing history consent after reopen");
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

    void choose(const QString& command, const char* pickerId, const QString& path) const
    {
        send(command);
        auto* picker = control<QFileDialog>(pickerId);
        picker->selectFile(path);
        verify(picker->selectedFiles() == QStringList{path}, "wrong synthetic attachment selected");
        static_cast<QDialog*>(picker)->accept();
        control<QAbstractButton>("LoomAiRemoveAttachment");
    }

    void review(bool history, const QString& scope = {}) const
    {
        control<QDialog>(history ? "LoomAiHistoryConsent" : "LoomAiApproveAttachment");
        const auto text = control<QLabel>("LoomAiConfirmMessage")->text();
        verify(!state.busy && text.contains(endpoint) && text.contains(model) && (scope.isEmpty() || text.contains(scope)) &&
               bool(visible<QAbstractButton>("LoomAiCurrentOnly")) == history, "wrong attachment or history review scope");
    }

    void rejectHistory(const QString& name = {}) const
    {
        review(true, name);
        const auto count = state.turns.size();
        const auto draft = control<QPlainTextEdit>("LoomAiComposer")->toPlainText();
        verify(control<QDialog>("LoomAiHistoryConsent")->grab().save(
                   name.isEmpty() ? "start-history-consent.png" : "start-image-consent.png"), "cannot capture consent");
        click("LoomAiReject");
        until([&] { return !visible<QDialog>("LoomAiHistoryConsent"); }, "history review remained open");
        verify(!state.busy && state.turns.size() == count && control<QPlainTextEdit>("LoomAiComposer")->toPlainText() == draft,
               "denied history started a run or changed the draft");
    }

    QString reply(int count, const QString& name = {}) const
    {
        until([&] {
            checkUi();
            if (state.turns.size() < count || state.busy || state.turns.last().running) return false;
            const auto& turn = state.turns.last();
            if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
            verify(state.turns.size() == count && !turn.agent && !turn.cancelled && !turn.answer.trimmed().isEmpty() &&
                   (name.isEmpty() || turn.materialName == name), "unexpected direct reply or attachment");
            return true;
        }, "no direct reply to the approved message", 90000);
        return state.turns.last().answer;
    }

#ifdef LOOM_AI_TEST_IMAGES
    bool imageSetting(bool enabled) const
    {
        openInstalledModelSettings();
        verify(control<QLineEdit>("LoomAiEndpoint")->text() == endpoint && control<QLineEdit>("LoomAiModelId")->text() == model,
               "unexpected image destination");
        auto* toggle = control<QCheckBox>("LoomAiEnableImageInput");
        const bool prior = toggle->isChecked();
        toggle->setChecked(enabled);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "image setting did not save");
        return prior;
    }

    static bool red(const QString& answer)
    {
        return answer.contains("红") || answer.contains("red", Qt::CaseInsensitive);
    }
#endif

    QWidget* page;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
    QString original, model;
    const QString endpoint = loopbackEndpoint();
};
}

void exerciseAttachments(InstalledHost& host)
{
#ifdef LOOM_AI_TEST_HISTORY
    {
        Attachments test(host);
        test.history();
        test.finish();
    }
#endif
#ifdef LOOM_AI_TEST_IMAGES
    {
        Attachments test(host);
        test.images(host);
        test.finish();
    }
#endif
}
