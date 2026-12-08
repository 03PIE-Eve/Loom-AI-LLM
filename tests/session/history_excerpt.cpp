#include "session_controller.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;
using View = loom::ai::ui::WorkbenchView;

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}
template<class T> T* widget(QWidget* page, const char* name)
{
    auto* item = page->findChild<T*>(name);
    require(item, name);
    return item;
}
template<class Check> void waitFor(Check check, const char* message)
{
    QElapsedTimer timer;
    timer.start();
    while (!check() && timer.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    require(check(), message);
}
void key(QWidget* widget, int code)
{
    QKeyEvent press(QEvent::KeyPress, code, Qt::NoModifier);
    QApplication::sendEvent(widget, &press);
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QTemporaryDir directory;
    try {
        require(directory.isValid(), "temporary storage unavailable");
        const QString selected = QStringLiteral("可以引用的片段🌙");
        const auto endpoint = defaultVllmEndpoint();
        HistoryAdmission source;
        {
            HistoryStore history(directory.path());
            HistorySubmission seed{{}, "seed", "PRIVATE-PROMPT", "vllm", "fixture", endpoint.toString()};
            seed.materials.append({"private.md", "PRIVATE-FILE", true, endpoint.toString(), {}, {}});
            source = history.submit(seed);
            require(history.finish(source.runId, source.attemptId, HistoryOutcome::Completed,
                                   "PRIVATE-ANSWER\r\n" + selected + "\r\nPRIVATE-END"), "seed public answer");
        }
        QVector<ModelRequest> observed;
        auto dispatch = std::make_shared<ModelDispatch>(
            [&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
                observed.append(request);
                return ModelResult{ModelStatus::Completed, {}, "ok", {}};
            }, nullptr);
        SessionController controller(directory.path(), dispatch);
        controller.bindTo({});
        auto page = controller.createPage();
        page->resize(960, 720);
        page->show();
        auto* prompt = widget<QPlainTextEdit>(page.get(), "loomAiPrompt");
        auto* send = widget<QPushButton>(page.get(), "loomAiSend");
        auto* menu = widget<QListWidget>(page.get(), "loomAiComposerMenu");
        waitFor([&] { return page->findChild<QPushButton*>("loomAiReport") != nullptr; }, "stored turn never appeared");
        page->activateWindow();
        prompt->setFocus();
        QApplication::processEvents();
        prompt->setPlainText("summarize ");
        prompt->moveCursor(QTextCursor::End);
        prompt->insertPlainText("@");
        require(menu->isVisible() && menu->count() == 2, "expected one selectable public answer");
        key(prompt, Qt::Key_Down);
        key(prompt, Qt::Key_Return);
        auto* picker = widget<QDialog>(page.get(), "loomAiExcerptPicker");
        auto* contents = widget<QPlainTextEdit>(picker, "loomAiExcerptText");
        auto cursor = contents->textCursor();
        cursor.setPosition(contents->toPlainText().indexOf(selected));
        cursor.setPosition(cursor.position() + selected.size(), QTextCursor::KeepAnchor);
        contents->setTextCursor(cursor);
        widget<QPushButton>(picker, "loomAiUseExcerpt")->click();
        require(!send->isEnabled(), "missing material consent");
        widget<QCheckBox>(page.get(), "loomAiAllowMaterialUpload")->click();
        require(send->isEnabled(), "authorized excerpt unavailable");
        send->click();
        waitFor([&] { return page->findChildren<QPushButton*>("loomAiReport").size() == 2; }, "submitted excerpt did not settle");
        auto drained = controller.stop();
        waitFor([&] { return drained.isReady(); }, "controller retirement");
        require(drained.tryResult()->hasValue(), "controller failed to drain");

        require(observed.size() == 1 && observed.first().messages.size() == 1, "unselected conversation history sent");
        const auto& request = observed.first();
        require(request.messages.first().content == "summarize" && request.materials.size() == 1, "unexpected model input");
        require(request.materials.first().content == selected && request.materials.first().allowModelSend,
                "unselected answer text or file leaked");
        HistoryStore reopened(directory.path());
        const auto turns = reopened.turns(source.conversationId);
        require(turns.size() == 2 && turns.last().status == "completed" && turns.last().materials.size() == 1, "bad history");
        const auto& excerpt = turns.last().materials.first();
        require(excerpt.name.contains(source.runId) && excerpt.content == selected.toUtf8() &&
                excerpt.approvedEndpoint == endpoint.toString(), "excerpt origin, text or endpoint changed on reopen");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
