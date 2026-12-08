#include "composer_menu.hpp"

#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QTextBlock>

namespace loom::ai::ui {

ComposerMenu::ComposerMenu(QPlainTextEdit* editor, Choices choices, Activate activate)
    : QListWidget(editor->parentWidget()), editor_(editor), choices_(std::move(choices)), activate_(std::move(activate))
{
    setObjectName("loomAiComposerMenu");
    setAccessibleName(tr("编辑器候选项"));
    setFocusPolicy(Qt::NoFocus);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    hide();
    editor_->installEventFilter(this);
    connect(editor_, &QPlainTextEdit::textChanged, this, &ComposerMenu::refresh);
    connect(editor_, &QPlainTextEdit::cursorPositionChanged, this, &ComposerMenu::refresh);
    connect(this, &QListWidget::itemClicked, this, &ComposerMenu::accept);
}

void ComposerMenu::refreshIfOpen()
{
    if (!isHidden()) refresh();
}

void ComposerMenu::refresh()
{
    hide();
    if (!editor_->isEnabled() || !editor_->hasFocus()) return;
    const auto cursor = editor_->textCursor();
    if (cursor.hasSelection()) return;
    const auto line = cursor.block().text();
    const int end = cursor.positionInBlock();
    if (end < line.size() && !line.at(end).isSpace()) return;
    int start = end;
    while (start > 0 && !line.at(start - 1).isSpace()) --start;
    if (start == end) return;
    const QChar trigger = line.at(start);
    if (trigger != '/' && trigger != '@') return;
    const auto query = line.mid(start + 1, end - start - 1);
    clear();
    for (const auto& choice : choices_(trigger)) {
        if (!choice.label.contains(query, Qt::CaseInsensitive)) continue;
        auto* row = new QListWidgetItem(choice.label, this);
        row->setData(Qt::UserRole, choice.id);
    }
    if (!count()) return;
    tokenStart_ = cursor.block().position() + start;
    setCurrentRow(0);
    setFixedHeight(qMin(5, count()) * sizeHintForRow(0) + 2 * frameWidth());
    show();
}

void ComposerMenu::accept(QListWidgetItem* item)
{
    if (!item || isHidden()) return;
    const QString action = item->data(Qt::UserRole).toString();
    hide();
    auto cursor = editor_->textCursor();
    cursor.setPosition(tokenStart_, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    editor_->setTextCursor(cursor);
    activate_(action);
}

bool ComposerMenu::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != editor_ || isHidden()) return false;
    if (event->type() == QEvent::FocusOut) { hide(); return false; }
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::ShortcutOverride) return false;
    const auto* key = static_cast<QKeyEvent*>(event);
    switch (key->key()) {
    case Qt::Key_Escape:
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Down:
    case Qt::Key_Up:
        break;
    default:
        return false;
    }
    if (event->type() == QEvent::ShortcutOverride) { event->accept(); return true; }
    if (key->key() == Qt::Key_Escape) hide();
    else if (key->key() == Qt::Key_Down) setCurrentRow((currentRow() + 1) % count());
    else if (key->key() == Qt::Key_Up) setCurrentRow((currentRow() + count() - 1) % count());
    else if (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier) accept(currentItem());
    return true;
}

} // namespace loom::ai::ui
