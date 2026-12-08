#include "workbench_view.hpp"

#include <QApplication>
#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBrowser>
#include <iostream>
#include <stdexcept>

using namespace loom::ai::ui;
namespace {
void check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}
template<class T> T* get(QWidget& root, const char* name)
{
    auto* w = root.findChild<T*>(name);
    check(w, name);
    return w;
}
void key(QWidget* target, int code, Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QKeyEvent press(QEvent::KeyPress, code, mods);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, code, mods);
    QApplication::sendEvent(target, &release);
}

void navigationFlow()
{
    WorkbenchView view;
    view.resize(1020, 650);
    view.show();
    view.activateWindow();
    const QVector<SessionSummary> sessions{{"a","First"}, {"b","Second"}};
    view.setSessions(sessions, "a");
    QVector<Message> conversation;
    for (int i = 0; i < 20; ++i) {
        QString question = QStringLiteral("question %1").arg(i);
        if (i == 5) question += QString("\r\nline").repeated(65) + " tail-of-question";
        conversation.append({Message::Kind::User, question});
        QString answer = QStringLiteral("answer %1").arg(i);
        if (i == 11) answer = "**Long** " + answer + QString("\n\nparagraph ").repeated(45) + "Needle. and NEEDLE.";
        conversation.append({Message::Kind::Assistant, answer, {}, {{"private", "private bytes"}}, QString::number(i)});
    }
    conversation.append({Message::Kind::System, "system secret"});
    conversation.append({Message::Kind::Tool, "tool", "tool secret"});
    conversation.append({Message::Kind::Assistant, "unsettled"});
    view.setTranscript(conversation, "streaming secret");
    for (int i=0; i<3; ++i) QApplication::processEvents();
    auto* prompt = get<QPlainTextEdit>(view, "loomAiPrompt");
    auto* nav = get<QWidget>(view, "loomAiTranscriptNavigation");
    auto* search = get<QLineEdit>(view, "loomAiTranscriptFind");
    auto* outline = get<QComboBox>(view, "loomAiOutline");
    auto* count = get<QLabel>(view, "loomAiFindCount");
    auto* bar = get<QScrollArea>(view, "loomAiTranscriptScroll")->verticalScrollBar();
    check(!nav->isVisible() && bar->maximum() > 100, "long transcript with closed navigation");
    prompt->setFocus();
    key(prompt, Qt::Key_F, Qt::ControlModifier);
    check(nav->isVisible() && search->hasFocus() && outline->count() == 40, "Ctrl+F opens public Q&A outline");
    search->setText("needle.");
    check(count->text() == "1/2" && outline->currentData() == "11", "literal, case-insensitive matches in rendered answer");
    auto* answer = [&]() -> QTextBrowser* {
        for (auto* browser : view.findChildren<QTextBrowser*>()) if (!browser->extraSelections().isEmpty()) return browser;
        return nullptr;
    }();
    check(answer != nullptr && answer->extraSelections().first().cursor.selectedText() == "Needle.", "real Markdown body highlighted");
    key(search, Qt::Key_Return);
    check(count->text() == "2/2" && answer->extraSelections().first().cursor.selectedText() == "NEEDLE.", "next occurrence in same answer");
    get<QPushButton>(view, "loomAiNextMatch")->click();
    check(count->text() == "1/2", "search wraps");
    get<QPushButton>(view, "loomAiPreviousMatch")->click();
    check(count->text() == "2/2", "backward search wraps");
    const int before = bar->value();
    view.setStreamingDraft(QString("stream ").repeated(300));
    for (int i=0; i<3; ++i) QApplication::processEvents();
    check(bar->value() == before && before < bar->maximum() && before > 0, "streaming preserves selected historical position");
    conversation.append({Message::Kind::Assistant, "needle.", {}, {}, "new"});
    view.setTranscript(conversation);
    QApplication::processEvents();
    check(count->text() == "2/3" && outline->currentData() == "11", "committed replies searchable, previous selection survives rebuilding");
    search->setText("secret");
    check(count->text() == "0/0", "stream, tool details and internal metadata excluded");
    search->setText("private bytes");
    check(count->text() == "0/0", "material snapshot excluded");
    search->setText("**Long**");
    check(count->text() == "0/0", "search reflects rendered Markdown, not markup");
    search->setText("question 5");
    const int startOfQuestion = bar->value();
    search->setText("tail-of-question");
    check(bar->value() > startOfQuestion + 300, "long question scrolls to the selected line");
    search->setText("question 0");
    check(count->text() == "1/1" && bar->value() <= 25, "question index anchors first real user bubble");
    const int last = outline->count() - 1;
    outline->setCurrentIndex(last);
    QMetaObject::invokeMethod(outline, "activated", Q_ARG(int, last));
    check(outline->currentData() == "new" && search->text().isEmpty() && bar->value() > 500, "outline jumps to final committed answer");
    view.setSessions(sessions, "b");
    check(outline->count() == 0 && search->text().isEmpty(), "switch invalidates previous conversation immediately");
    view.setTranscript({{Message::Kind::User, "different"}});
    check(outline->count() == 1, "new transcript rebuilt");
    search->setFocus();
    key(search, Qt::Key_Escape);
    check(!nav->isVisible() && prompt->hasFocus(), "Escape closes navigation and returns to composer");
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try { navigationFlow(); } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
