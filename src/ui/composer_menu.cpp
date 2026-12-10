#include "composer_menu.hpp"
#include "workspace_directory_reference.hpp"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QScopedValueRollback>
#include <QSet>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTextBlock>
#include <utility>

namespace loom::ai::ui {
namespace {
constexpr int directoryRole = Qt::UserRole + 1;
constexpr int drillWidth = 26;

struct Token {
    int start;
    QChar trigger;
    QString query;
    bool quoted;
};

std::optional<Token> tokenAt(const QTextCursor& cursor)
{
    if (cursor.hasSelection()) return {};
    const auto line = cursor.block().text();
    const int end = cursor.positionInBlock();
    for (int start = 0; start < end;) {
        if (line.at(start).isSpace()) {
            ++start;
            continue;
        }
        const auto trigger = line.at(start);
        const bool quoted = trigger == '@' && start + 1 < line.size() && line.at(start + 1) == '"';
        int stop = start;
        if (quoted) {
            const int closing = line.indexOf('"', start + 2);
            const int nextBoundary = end < line.size() && line.at(end).isSpace() ? end : line.size();
            stop = closing < 0 ? nextBoundary : closing + 1;
        }
        while (stop < line.size() && !line.at(stop).isSpace()) ++stop;
        if (stop < end) {
            start = stop;
            continue;
        }
        if (stop != end || (trigger != '/' && trigger != '@')) return {};
        const int queryStart = start + (quoted ? 2 : 1);
        auto query = line.mid(queryStart, end - queryStart);
        if (quoted && query.endsWith('"')) query.chop(1);
        if (quoted && query.contains('"')) return {};
        return Token{cursor.block().position() + start, trigger, std::move(query), quoted};
    }
    return {};
}

struct DirectoryQuery {
    QString parent;
    QString prefix;
};

std::optional<DirectoryQuery> directoriesFor(const Token& token)
{
    if (token.trigger != '@' || token.query.startsWith('/')) return {};
    const auto path = token.query.endsWith('/') ? token.query.left(token.query.size() - 1) : token.query;
    if (!isWorkspaceDirectoryPath(path, true)) return {};
    const int slash = token.query.lastIndexOf('/');
    return DirectoryQuery{slash < 0 ? QString{} : token.query.left(slash), token.query.mid(slash + 1)};
}

QRect drillArea(const QRect& row)
{
    const int width = qMin(drillWidth, row.width());
    return QRect(row.right() - width + 1, row.top(), width, row.height());
}

class DirectoryChoiceDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (!index.data(directoryRole).isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem row(option);
        initStyleOption(&row, index);
        row.text = row.fontMetrics.elidedText(row.text, Qt::ElideRight, qMax(0, row.rect.width() - drillWidth - 8));
        const auto* style = row.widget ? row.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &row, painter, row.widget);
        QStyleOption arrow;
        arrow.rect = drillArea(row.rect).adjusted(7, 3, -7, -3);
        arrow.palette = row.palette;
        arrow.state = row.state;
        style->drawPrimitive(QStyle::PE_IndicatorArrowRight, &arrow, painter, row.widget);
    }
};
}

ComposerMenu::ComposerMenu(QPlainTextEdit* editor, Choices choices, Activate activate,
                           RequestDirectories requestDirectories, CancelDirectories cancelDirectories,
                           ChooseDirectory chooseDirectory)
    : QListWidget(editor->parentWidget()), editor_(editor), choices_(std::move(choices)), activate_(std::move(activate)),
      requestDirectories_(std::move(requestDirectories)), cancelDirectories_(std::move(cancelDirectories)),
      chooseDirectory_(std::move(chooseDirectory))
{
    setObjectName("loomAiComposerMenu");
    setAccessibleName(tr("编辑器候选项"));
    setItemDelegate(new DirectoryChoiceDelegate(this));
    setFocusPolicy(Qt::NoFocus);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    hide();
    editor_->installEventFilter(this);
    connect(editor_, &QPlainTextEdit::textChanged, this, &ComposerMenu::refresh);
    connect(editor_, &QPlainTextEdit::cursorPositionChanged, this, &ComposerMenu::refresh);
    connect(this, &QListWidget::itemClicked, this, [this](QListWidgetItem* row) { accept(row, mouseDrills_); });
}

void ComposerMenu::refreshIfOpen()
{
    if (!isHidden()) refresh();
}

void ComposerMenu::setDirectoriesAvailable(bool available)
{
    cancelDirectoryLookup();
    directoriesAvailable_ = available && requestDirectories_ && chooseDirectory_;
}

void ComposerMenu::resetDirectoryLookup()
{
    if (!directoryLookup_) return;
    directoryLookup_.reset();
    if (cancelDirectories_) cancelDirectories_();
}

void ComposerMenu::cancelDirectoryLookup()
{
    resetDirectoryLookup();
    tokenStart_ = -1;
    clear();
    hide();
}

void ComposerMenu::setDirectoryCandidates(quint64 epoch, const QStringList& paths)
{
    if (!directoryLookup_ || directoryLookup_->epoch != epoch || !directoryLookup_->pending) return;
    auto& lookup = *directoryLookup_;
    lookup.pending = false;
    const auto prefix = lookup.parent.isEmpty() ? QString{} : lookup.parent + '/';
    QSet<QString> seen;
    for (const auto& path : paths) {
        if (!isWorkspaceDirectoryPath(path) || !path.startsWith(prefix) || path.mid(prefix.size()).contains('/') ||
            seen.contains(path)) continue;
        seen.insert(path);
        lookup.paths.append(path);
    }
    refresh();
}

void ComposerMenu::refresh()
{
    if (editing_) return;
    const auto token = editor_->isEnabled() && editor_->hasFocus() ? tokenAt(editor_->textCursor()) : std::nullopt;
    if (!token) {
        cancelDirectoryLookup();
        return;
    }
    const auto query = directoriesAvailable_ ? directoriesFor(*token) : std::nullopt;
    if (!query) {
        resetDirectoryLookup();
    } else if (!directoryLookup_ || directoryLookup_->start != token->start || directoryLookup_->parent != query->parent) {
        resetDirectoryLookup();
        directoryLookup_ = DirectoryLookup{++directoryEpoch_, token->start, query->parent, {}, true};
        requestDirectories_(directoryEpoch_, query->parent);
    }
    clear();
    const auto add = [&](const QString& id, const QString& label) {
        auto* row = new QListWidgetItem(label, this);
        row->setData(Qt::UserRole, id);
        return row;
    };
    if (query && directoryLookup_ && directoryLookup_->parent == query->parent) {
        for (const auto& path : directoryLookup_->paths) {
            const auto leaf = path.mid(path.lastIndexOf('/') + 1);
            if (!leaf.startsWith(query->prefix, Qt::CaseInsensitive)) continue;
            auto* row = add(QStringLiteral("directory:") + path, leaf + '/');
            row->setData(directoryRole, path);
            row->setToolTip(tr("%1/ · Tab 或右箭头浏览下一级").arg(path));
        }
    }
    for (const auto& choice : choices_(token->trigger))
        if (choice.label.contains(token->query, Qt::CaseInsensitive)) add(choice.id, choice.label);
    tokenStart_ = token->start;
    if (count() == 0) {
        hide();
        return;
    }
    setCurrentRow(0);
    setFixedHeight(qMin(5, count()) * sizeHintForRow(0) + 2 * frameWidth());
    show();
}

void ComposerMenu::accept(QListWidgetItem* item, bool drill)
{
    if (!item || isHidden()) return;
    auto cursor = editor_->textCursor();
    const auto token = tokenAt(cursor);
    if (!token || token->start != tokenStart_) return;
    const auto relative = item->data(directoryRole).toString();
    const auto action = item->data(Qt::UserRole).toString();
    const auto mention = relative.isEmpty() ? QString{} : directoryReferenceText(relative, drill, token->quoted);
    if (!drill) cancelDirectoryLookup();
    {
        const QScopedValueRollback<bool> edit(editing_, true);
        const bool reuseSpace = editor_->document()->characterAt(cursor.position()) == QLatin1Char(' ');
        cursor.setPosition(token->start, QTextCursor::KeepAnchor);
        if (relative.isEmpty()) {
            cursor.removeSelectedText();
        } else {
            cursor.insertText(drill || reuseSpace ? mention : mention + ' ');
            if (!drill && reuseSpace) cursor.movePosition(QTextCursor::NextCharacter);
        }
        editor_->setTextCursor(cursor);
    }
    if (relative.isEmpty()) activate_(action);
    else if (drill) refresh();
    else chooseDirectory_(token->start, relative, mention);
}

bool ComposerMenu::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != editor_) return false;
    if (event->type() == QEvent::FocusOut || event->type() == QEvent::Hide) {
        cancelDirectoryLookup();
        return false;
    }
    if (event->type() == QEvent::FocusIn && directoriesAvailable_) {
        refresh();
        return false;
    }
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::ShortcutOverride) return false;
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->modifiers() != Qt::NoModifier && key->modifiers() != Qt::KeypadModifier) return false;
    if (isHidden() && (!directoryLookup_ || key->key() != Qt::Key_Escape)) return false;
    switch (key->key()) {
    case Qt::Key_Right:
    case Qt::Key_Tab:
        if (!currentItem() || !currentItem()->data(directoryRole).isValid()) return false;
        break;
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
    if (key->key() == Qt::Key_Escape) cancelDirectoryLookup();
    else if (key->key() == Qt::Key_Down) setCurrentRow((currentRow() + 1) % count());
    else if (key->key() == Qt::Key_Up) setCurrentRow((currentRow() + count() - 1) % count());
    else accept(currentItem(), key->key() == Qt::Key_Right || key->key() == Qt::Key_Tab);
    return true;
}

void ComposerMenu::mouseReleaseEvent(QMouseEvent* event)
{
    auto* row = itemAt(event->pos());
    const bool drill = event->button() == Qt::LeftButton && row && row->data(directoryRole).isValid() &&
        drillArea(visualItemRect(row)).contains(event->pos());
    const QScopedValueRollback<bool> click(mouseDrills_, drill);
    QListWidget::mouseReleaseEvent(event);
}

} // namespace loom::ai::ui
