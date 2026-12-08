#include "workbench_view.hpp"
#include "../../src/context_scope.hpp"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <iostream>
#include <stdexcept>

using namespace loom::ai::ui;
using loom_ai::ContextSummaryTurn;
namespace {
void check(bool ok, const char* error) { if (!ok) throw std::runtime_error(error); }
template<class T> T* get(QWidget& root, const char* name) {
    auto* found = root.findChild<T*>(name); check(found, name); return found;
}
void cleanup() { QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
void exercise()
{
    WorkbenchView view;
    view.show();
    const QVector<SessionSummary> sessions{{"a","First"}, {"b","Other"}};
    view.setSessions(sessions, "a");
    const QVector<ContextSummaryTurn> turns{{"one","Q1 %2","A1 %3"}, {"two","Q2 recent","A2 recent"}};
    QVector<Message> rows{{Message::Kind::User, "Q1 %2", {}, {{"hidden file","secret material"}}},
                          {Message::Kind::Tool,"tool","private detail"},
                          {Message::Kind::Assistant,"A1 %3",{},{},"one"},
                          {Message::Kind::User,"Q2 recent"},
                          {Message::Kind::Assistant,"A2 recent",{},{},"two"}};
    view.setTranscript(rows, "stream secret");
    view.setContextSummaryState(true, false);
    const ModelSettings route;
    QString opened, generated, boundary, applied, cancelled, restored;
    QObject connections;
    QObject::connect(&view, &WorkbenchView::contextSummaryOpenRequested, &connections, [&](auto id){ opened=id; });
    QObject::connect(&view, &WorkbenchView::contextSummaryGenerateRequested, &connections, [&](auto id,auto end){ generated=id; boundary=end; });
    QObject::connect(&view, &WorkbenchView::contextSummaryApplyRequested, &connections, [&](auto id){ applied=id; });
    QObject::connect(&view, &WorkbenchView::contextSummaryCancelRequested, &connections, [&](auto id){ cancelled=id; });
    QObject::connect(&view, &WorkbenchView::fullHistoryRequested, &connections, [&](auto id){ restored=id; });
    auto open = [&](const QString& id) -> QDialog* {
        cleanup(); view.openContextSummary(id, "a", turns, QUrl(route.endpoint), route.model);
        return get<QDialog>(view, "loomAiSummaryDialog");
    };
    auto* marker = get<QPushButton>(view, "loomAiContextSummary");
    marker->click();
    check(opened=="a" && generated.isEmpty(), "opening never sends");
    auto* dialog = open("preview");
    auto* end = get<QComboBox>(*dialog, "loomAiSummaryEnd");
    auto* source = get<QPlainTextEdit>(*dialog, "loomAiSummarySource");
    auto* generate = get<QPushButton>(*dialog, "loomAiSummaryGenerate");
    auto* apply = get<QPushButton>(*dialog, "loomAiSummaryApply");
    check(end->currentData() == "one" && source->toPlainText().contains("Q1 %2") && source->toPlainText().contains("A1 %3")
          && !source->toPlainText().contains("recent") && !source->toPlainText().contains("secret")
          && !source->toPlainText().contains("private"), "exact public prefix, latest turn excluded by default");
    const auto target = get<QLabel>(*dialog, "loomAiSummaryTarget")->text();
    check(target.contains(route.endpoint) && target.contains(route.model), "receiving route visible before consent");
    end->setCurrentIndex(1);
    check(source->toPlainText().contains("A2 recent") && generated.isEmpty(), "choosing scope does not call model");
    generate->click();
    check(generated=="preview" && boundary=="two" && !end->isEnabled() && apply->isHidden(), "frozen scope sent once on consent");
    view.setContextSummaryResult("stale", "wrong result");
    check(apply->isHidden(), "foreign response ignored");
    view.setContextSummaryResult("preview", "short result");
    check(!apply->isHidden() && applied.isEmpty() && get<QPlainTextEdit>(*dialog, "loomAiSummaryPreview")->toPlainText()=="short result",
          "preview remains unapplied until explicit action");
    apply->click();
    check(applied=="preview" && !apply->isEnabled(), "apply sent once after separate confirmation");
    view.closeContextSummary("preview");
    check(cancelled.isEmpty(), "confirmed close does not cancel applied scope");

    dialog = open("cancel-test");
    get<QPushButton>(*dialog, "loomAiSummaryGenerate")->click(); dialog->reject();
    check(cancelled=="cancel-test", "cancel terminates ongoing request");
    dialog = open("changed");
    get<QPushButton>(*dialog, "loomAiSummaryGenerate")->click();
    view.setContextSummaryResult("changed", "summary");
    auto updated = rows; updated[2].text = "edited source";
    view.setTranscript(updated);
    check(cancelled=="changed", "changed source retires stale preview");
    view.setTranscript(rows);
    dialog = open("route");
    get<QPushButton>(*dialog, "loomAiSummaryGenerate")->click();
    view.setModelSettings({"replay",{},{},false});
    check(cancelled=="route", "changed endpoint retires active generation");
    view.setContextSummaryState(false, true, false);
    check(marker->isVisible() && marker->toolTip().contains(QStringLiteral("完整历史")), "stored but mismatched route marked truthfully");
    cleanup();
    view.openContextSummary("restore", "a", turns, {}, {}, "persisted summary");
    dialog = get<QDialog>(view,"loomAiSummaryDialog");
    check(get<QPushButton>(*dialog, "loomAiSummaryGenerate")->isHidden(), "offline cannot generate");
    check(get<QPlainTextEdit>(*dialog,"loomAiSavedSummary")->toPlainText()=="persisted summary", "offline can inspect saved choice");
    get<QPushButton>(*dialog,"loomAiRestoreFullHistory")->click();
    check(restored=="a", "restore targets current stored conversation");

    view.setModelSettings(route);
    view.setContextSummaryState(true,false);
    view.setTranscript({rows[0],rows[2]});
    cleanup();
    view.openContextSummary("single", "a", {turns[0]}, QUrl(route.endpoint), route.model);
    dialog=get<QDialog>(view,"loomAiSummaryDialog");
    check(!get<QPushButton>(*dialog,"loomAiSummaryGenerate")->isEnabled(), "one-turn history requires deliberate boundary choice");
    view.setSessions(sessions, "b");
    check(cancelled=="single", "session change discards ticket");
    cleanup();
    view.openContextSummary("late", "a", turns, QUrl(route.endpoint), route.model);
    check(cancelled=="late" && !view.findChild<QDialog*>("loomAiSummaryDialog"), "stale opening response cannot bind to other conversation");
}
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try { exercise(); } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
