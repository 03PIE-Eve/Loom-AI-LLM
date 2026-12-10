#include "session_controller.hpp"
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeWidget>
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

static void catalogOrderRaces()
{
    QTemporaryDir history;
    check(history.isValid(), "ordering fixture directory");
    QString first, hidden, last;
    {
        HistoryStore db(history.path());
        first = db.createConversation("Visible A");
        hidden = db.createConversation("Hidden");
        last = db.createConversation("Visible B");
    }
    SessionController controller(history.path());
    controller.bindTo({});
    auto page = controller.createPage();
    auto& view = *static_cast<View*>(page.get());
    auto* catalog = view.findChild<QTreeWidget*>("loomAiSessions");
    auto* sort = view.findChild<QComboBox*>("loomAiSessionOrderMode");
    auto* search = view.findChild<QLineEdit*>("loomAiCatalogSearch");
    check(catalog && sort && search, "ordering controls");
    const auto rows = [&] {
        QStringList result;
        for (int row = 0; row < catalog->topLevelItemCount(); ++row)
            result.append(catalog->topLevelItem(row)->data(0, Qt::UserRole).toString());
        return result;
    };
    until([&] { return sort->isEnabled() && rows() == QStringList{last, hidden, first}; }, "initial recent fallback order");

    view.sessionOrderModeRequested("manual");
    view.sessionOrderModeRequested("recent");
    // The filter's reply is posted after the Manual request on the same history lane.
    search->setText("Visible");
    until([&] { return sort->isEnabled() && rows() == QStringList{last, first}; }, "pending mode and filter replies");
    QSettings prefs(history.filePath("models.ini"), QSettings::IniFormat);
    check(sort->currentData() == "recent" && !prefs.contains("catalog/sessionOrdering"),
          "latest explicit Recent cancels pending Manual without saving a snapshot");

    // The rename takes effect in storage before the move, while the user still sees only A and B.
    view.renameSessionRequested(hidden, "Visible hidden");
    view.sessionReorderRequested(first, last, true);
    until([&] { return sort->isEnabled() && sort->currentData() == "manual" && rows().size() == 3; },
          "rename and reorder both settle");
    check(rows() == QStringList{first, hidden, last}, "only rows in the rendered filter swap their prior slots");
    auto closed = controller.stop();
    until([&] { return closed.isReady(); }, "ordering fixture retirement");
    check(closed.tryResult()->hasValue(), "ordering fixture retirement result");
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
        catalogOrderRaces();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
