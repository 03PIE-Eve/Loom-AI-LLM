#include "workbench_view.hpp"
#include <loom_ai/skills.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <cstdlib>
#include <iostream>

using namespace loom::ai::ui;

namespace {
void check(bool ok, const char* reason)
{
    if (!ok) { std::cerr << reason << '\n'; std::exit(1); }
}

template<class T> T* get(QWidget& parent, const char* name)
{
    auto* widget = parent.findChild<T*>(name);
    check(widget != nullptr, name);
    return widget;
}

void key(QWidget* widget, int code, QString text = {}, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QKeyEvent press(QEvent::KeyPress, code, modifiers, text);
    QApplication::sendEvent(widget, &press);
}

void focusEditor(WorkbenchView& view, QPlainTextEdit* editor, const QString& prefix = {})
{
    view.activateWindow();
    editor->setFocus();
    QApplication::processEvents();
    editor->setPlainText(prefix);
    editor->moveCursor(QTextCursor::End);
    check(editor->hasFocus(), "editor ready for input");
}

void commandFlow(WorkbenchView& view)
{
    auto* editor = get<QPlainTextEdit>(view, "loomAiPrompt");
    auto* menu = get<QListWidget>(view, "loomAiComposerMenu");
    auto* search = get<QLineEdit>(view, "loomAiCatalogSearch");
    bool created = false;
    QString selected;
    QObject receiver;
    QObject::connect(&view, &WorkbenchView::newSessionRequested, &receiver, [&] { created = true; });
    QObject::connect(&view, &WorkbenchView::sessionRequested, &receiver, [&](const QString& id) { selected = id; });
    focusEditor(view, editor);
    key(editor, Qt::Key_Slash, "/");
    check(menu->isVisible() && menu->count() == 4, "slash shows implemented commands");
    key(editor, Qt::Key_N, "n");
    check(menu->count() == 2, "in-place filtering");
    key(editor, Qt::Key_E, "e");
    check(menu->count() == 1, "unambiguous command");
    key(editor, Qt::Key_Return);
    check(created && editor->toPlainText().isEmpty(), "command executed without submitting text");

    focusEditor(view, editor, "draft ");
    editor->insertPlainText("/sessions");
    key(editor, Qt::Key_Return);
    check(search->hasFocus() && editor->toPlainText() == "draft ", "search gets focus, original draft remains");
    key(search, Qt::Key_Return);
    check(selected == "a", "sidebar enters a search result by durable ID");
    search->setText("unmatched");
    selected.clear();
    key(search, Qt::Key_Return);
    check(selected.isEmpty(), "pending search never enters a stale unmatched row");
    search->clear();

    focusEditor(view, editor);
    editor->insertPlainText("/model");
    key(editor, Qt::Key_Return);
    get<QDialog>(view, "loomAiModelSettings")->reject();
    focusEditor(view, editor, "https:");
    key(editor, Qt::Key_Slash, "/");
    check(menu->isHidden(), "URLs do not invoke commands");
    focusEditor(view, editor, "mail");
    key(editor, Qt::Key_At, "@");
    check(menu->isHidden(), "email addresses do not invoke references");
    focusEditor(view, editor);
    key(editor, Qt::Key_Slash, "/");
    key(editor, Qt::Key_Escape);
    check(menu->isHidden() && editor->toPlainText() == "/", "escape preserves a literal trigger");
}

void skillFlow(WorkbenchView& view)
{
    using loom_ai::ports::skillPresetId;
    const auto selected = skillPresetId("outline", "1.2", QString(64, 'a'), "Outline the text.");
    const auto replacement = skillPresetId("outline", "1.3", QString(64, 'b'), "Outline approved text.");
    const auto reserved = skillPresetId("new", "1", QString(64, 'c'), "Describe a change.");
    const QVector<PresetChoice> options{{"materials", "Materials", true}, {selected, "Outline 1.2"}, {reserved, "New 1"}};
    auto* editor = get<QPlainTextEdit>(view, "loomAiPrompt");
    auto* menu = get<QListWidget>(view, "loomAiComposerMenu");
    auto* mode = get<QComboBox>(view, "loomAiMode");
    auto* preset = get<QComboBox>(view, "loomAiAgentPreset");
    auto* scope = get<QLabel>(view, "loomAiSkillScope");
    auto* send = get<QPushButton>(view, "loomAiSend");
    view.setAgentAvailable(true);
    view.setPresets({{selected, "Outline 1.2"}}, {});
    mode->setCurrentIndex(1);
    check(preset->currentIndex() == -1 && !scope->isVisible(), "catalog implicitly selected a skill");
    view.setPresets({{"skill-routing", "自动选择技能", false},{selected, "Outline 1.2"}}, {});
    check(preset->currentIndex() == -1 && !scope->isVisible(), "model routing implicitly selected");
    view.setPresets({{"skill-routing", "自动选择技能", false},{selected, "Outline 1.2"}}, "skill-routing");
    check(scope->isVisible() && scope->text().contains(QStringLiteral("直接回答")) &&
          scope->toolTip().contains("outline@1.2") && !scope->toolTip().contains('#'), "routing authority not visible");
    QString submission;
    {
        QObject probe;
        QObject::connect(&view, &WorkbenchView::sendRequested, &probe, [&](const QString&, const QString&, bool, bool, const QString& id) { submission = id; });
        editor->setPlainText("route question");
        send->click();
    }
    const auto admittedCatalog = view.submittedSkills("a", submission);
    check(admittedCatalog.size() == 1 && admittedCatalog.first().id == selected && admittedCatalog.first().label == "Outline 1.2",
          "submitted directory did not match visible title and revision");
    view.rejectSend("a",submission);
    view.setPresets(options, "materials");
    mode->setCurrentIndex(0);
    focusEditor(view, editor, "keep ");
    editor->insertPlainText("/outline");
    check(menu->count() == 1 && menu->item(0)->data(Qt::UserRole).toString() == selected, "wrong version in slash menu");
    key(editor, Qt::Key_Return);
    check(editor->toPlainText() == "keep " && mode->currentData().toBool() && preset->currentData() == selected &&
          scope->isVisible() && scope->toolTip() == selected && scope->text().contains("1.2"), "slash lost scope or draft");
    editor->insertPlainText("this text");
    QString applied, question;
    QObject receiver;
    QObject::connect(&view, &WorkbenchView::sendRequested, &receiver,
        [&](const QString& text, const QString& path, bool upload, bool, const QString&, const QString& preset) {
            applied = preset; question = text;
            check(path.isEmpty() && !upload, "skill acquired a file grant");
        });
    send->click();
    check(question == "keep this text" && applied == selected, "slash choice did not reach normal submission");
    focusEditor(view, editor);
    editor->insertPlainText("/new");
    check(menu->count() == 1 && menu->item(0)->data(Qt::UserRole).toString() == "new", "built-in command shadowed");
    key(editor, Qt::Key_Escape);

    view.setPresets({{"materials", "Materials", true}, {replacement, "Outline 1.3"}}, selected);
    editor->setPlainText("ordinary");
    check(preset->currentData() == selected && !send->isEnabled() && scope->isHidden(), "old version substituted");
    mode->setCurrentIndex(0);
    send->click();
    check(send->isEnabled() && applied.isEmpty() && question == "ordinary" && scope->isHidden(), "direct Q&A retained skill");
    view.setPresets({}, {});
    view.setAgentAvailable(false);
}

void excerptFlow(WorkbenchView& view)
{
    const QString answer = QStringLiteral("before\r\n月亮🌙\r\nafter");
    const auto normalized = HistoryExcerpt::displayText(answer);
    const QString selection = QStringLiteral("月亮🌙");
    const QString run = QStringLiteral("1-public-run");
    view.setTranscript({{Message::Kind::Tool, "tool-secret", "private tool detail"},
                        {Message::Kind::Assistant, answer, {}, {{"secret-source", "attachment bytes", "secret-id"}}, run},
                        {Message::Kind::Assistant, "unsaved answer"},
                        {Message::Kind::System, "internal state"}}, "streaming secret");
    auto* editor = get<QPlainTextEdit>(view, "loomAiPrompt");
    auto* menu = get<QListWidget>(view, "loomAiComposerMenu");
    auto* send = get<QPushButton>(view, "loomAiSend");
    auto* grant = get<QCheckBox>(view, "loomAiAllowMaterialUpload");
    auto* chip = get<QLabel>(view, "loomAiMaterial");

    const auto quote = [&] {
        focusEditor(view, editor, "question ");
        key(editor, Qt::Key_At, "@");
        check(menu->isVisible() && menu->count() == 2, "only local picker and saved public answer are offered");
        check(!menu->item(1)->text().contains("secret"), "no material bytes or tool details in picker");
        key(editor, Qt::Key_Down);
        key(editor, Qt::Key_Return);
        auto* dialog = get<QDialog>(view, "loomAiExcerptPicker");
        auto* accept = get<QPushButton>(*dialog, "loomAiUseExcerpt");
        auto* content = get<QPlainTextEdit>(*dialog, "loomAiExcerptText");
        check(!accept->isEnabled() && content->isReadOnly(), "explicitly selecting text is required");
        auto cursor = content->textCursor();
        cursor.setPosition(normalized.indexOf(selection));
        cursor.setPosition(cursor.position() + selection.size(), QTextCursor::KeepAnchor);
        content->setTextCursor(cursor);
        accept->click();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };

    quote();
    check(chip->text().contains(selection) && chip->toolTip().contains(run), "selected excerpt and origin are visible");
    check(grant->isVisible() && !send->isEnabled(), "excerpt requires consent on the receiving endpoint");
    grant->click();
    view.setModelSettings({"vllm", "other model", "http://127.0.0.1:8123/v1/chat/completions", false});
    check(!grant->isChecked() && !send->isEnabled(), "route change revokes excerpt consent");

    HistoryExcerpt submitted;
    QString token, path;
    bool upload = false;
    QObject receiver;
    QObject::connect(&view, &WorkbenchView::sendRequested, &receiver,
        [&](const QString&, const QString& material, bool allowed, bool, const QString& id) {
            submitted = view.submittedExcerpt("a", id);
            path = material; token = id; upload = allowed;
        });
    grant->click();
    send->click();
    check(upload && path.isEmpty() && submitted.runId == run && submitted.textFrom(answer) == selection,
          "authorized send identifies exactly the selected Unicode range");
    check(view.submittedExcerpt("b", token).runId.isEmpty() && view.submittedExcerpt("a", "wrong").runId.isEmpty(),
          "source is bound to the submitted session and identifier");
    get<QPushButton>(view, "loomAiRemoveMaterial")->click();
    check(view.submittedExcerpt("a", token).textFrom(answer) == selection, "later edits cannot mutate a submitted range");
    view.rejectSend("a", token);
    check(view.submittedExcerpt("a", token).runId.isEmpty(), "rejection drops that submission");

    quote();
    view.setAgentAvailable(true);
    view.setPresets({{"analysis", "messages only"}}, "analysis");
    get<QComboBox>(view, "loomAiMode")->setCurrentIndex(1);
    send->click();
    check(!upload && submitted.runId.isEmpty(), "messages-only policy omits excerpt");
    view.acceptSend("a", token);
    check(chip->isVisible() && editor->toPlainText().isEmpty(), "messages-only send preserves previously chosen excerpt");
    view.setAgentAvailable(false);
    focusEditor(view, editor, "file ");
    key(editor, Qt::Key_At, "@");
    key(editor, Qt::Key_Return);
    auto* picker = view.findChild<QFileDialog*>();
    check(picker != nullptr, "reference opens the existing file chooser");
    const QString file = "D:/test/material.md";
    QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, file));
    picker->reject();
    check(chip->toolTip() == file && !grant->isChecked(), "choosing a file replaces the excerpt and resets consent");
    grant->click();
    send->click();
    check(upload && path == file && submitted.runId.isEmpty(), "file follows the existing material path");
    view.setSessions({{"a","A"}, {"b","B"}}, "b");
    focusEditor(view, editor);
    key(editor, Qt::Key_At, "@");
    check(menu->count() == 1, "switching conversations never shows the previous transcript");
    check(HistoryExcerpt{run, 5, 2147483647}.textFrom(answer).isEmpty(), "out-of-bounds excerpt rejected");
    check(HistoryExcerpt{run, normalized.indexOf(selection) + 3, 1}.textFrom(answer).isEmpty(),
          "split Unicode scalar rejected");
}
}

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    WorkbenchView view;
    view.resize(980, 720);
    view.show();
    view.setSessions({{"a", "A"}, {"b", "B"}}, "a");
    commandFlow(view);
    skillFlow(view);
    excerptFlow(view);
    std::cout << "composer interactions passed\n";
}
