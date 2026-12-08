#include "session_controller.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;
using View = loom::ai::ui::WorkbenchView;

static void check(bool ok, const char* why)
{
    if (!ok) throw std::runtime_error(why);
}

template<class Predicate> static void until(Predicate predicate, const char* why)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < 8000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    check(predicate(), why);
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QTemporaryDir history, inputs;
    try {
        check(history.isValid() && inputs.isValid(), "temp directory");
        QSettings(history.filePath("models.ini"), QSettings::IniFormat).setValue("provider", "replay");
        QString selected;
        {
            SessionController controller(history.path());
            controller.bindTo({});
            auto page = controller.createPage();
            auto& view = *static_cast<View*>(page.get());
            auto* prompt = view.findChild<QPlainTextEdit*>("loomAiPrompt");
            auto* send = view.findChild<QPushButton*>("loomAiSend");
            auto* stop = view.findChild<QPushButton*>("loomAiStop");
            check(send && prompt && stop, "conversation controls");
            prompt->setPlainText("first");
            until([&] { return send->isEnabled(); }, "history initialization");
            send->click();
            until([&] { return prompt->toPlainText().isEmpty(); }, "first admission");
            until([&] { return stop->isHidden(); }, "first model completion");
            prompt->setPlainText("second");
            until([&] { return send->isEnabled(); }, "next input");
            QFile file(inputs.filePath("review.md"));
            check(file.open(QIODevice::WriteOnly) && file.write("immutable snapshot") == 18, "fixture");
            file.close();
            view.sendRequested("second", file.fileName(), false, false, "fixture-2", {});
            until([&] { return !stop->isHidden(); }, "second admission");
            until([&] { return stop->isHidden(); }, "second completion");
            // Model completion and the subsequent reload are two distinct owner turns.
            until([&] { return send->isEnabled(); }, "history commit");
            view.sendRequested("second", file.fileName(), false, false, "fixture-2", {});
            until([&] { return stop->isHidden() && send->isEnabled(); }, "replay checkout");
            prompt->setPlainText(QString(1200, 'x'));
            send->click();
            until([&] { return !stop->isHidden(); }, "third request started");
            stop->click();
            until([&] { return stop->isHidden(); }, "cancel settled");
            page.reset();
            page = controller.createPage();
            auto closed = controller.stop();
            until([&] { return closed.isReady(); }, "controller retirement");
            check(closed.tryResult()->hasValue(), "retirement result");
        }
        {
            HistoryStore db(history.path());
            auto sessions = db.conversations();
            check(sessions.size() == 1, "all turns in same conversation");
            selected = sessions.first().id;
            auto turns = db.turns(selected);
            check(turns.size() == 3, "idempotent receipt");
            check(turns[0].status == "completed" && turns[0].text.contains("first"), "first persisted reply");
            check(turns[1].status == "completed" && turns[1].text.contains("immutable snapshot"), "direct attachment");
            check(turns[2].status == "cancelled", "cancel persisted");
            bool reference = false;
            for (const auto& e : db.eventsAfter(selected, 0))
                if (e.kind == "reference" && e.runId == turns[1].runId) reference = true;
            check(reference, "direct reply references its accepted snapshot");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
