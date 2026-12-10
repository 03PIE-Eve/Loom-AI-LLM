#include "transcript_navigation.hpp"
#include "plan_checklist.hpp"

#include <QAbstractTextDocumentLayout>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QTextBrowser>
#include <QTextBlock>

namespace loom::ai::ui {

TranscriptNavigation::TranscriptNavigation(QScrollArea* scroll, std::function<void()> jumped, QWidget* parent)
    : QWidget(parent), scroll_(scroll), jumped_(std::move(jumped)), query_(new QLineEdit(this)),
      outline_(new QComboBox(this)), counter_(new QLabel(this)), previous_(new QPushButton(tr("上一处"), this)),
      next_(new QPushButton(tr("下一处"), this))
{
    setObjectName("loomAiTranscriptNavigation");
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    outline_->setObjectName("loomAiOutline");
    outline_->setPlaceholderText(tr("消息目录"));
    outline_->setAccessibleName(tr("消息目录"));
    outline_->setMinimumContentsLength(6);
    outline_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    query_->setObjectName("loomAiTranscriptFind");
    query_->setPlaceholderText(tr("查找本会话的提问和回答"));
    query_->setAccessibleName(query_->placeholderText());
    query_->setClearButtonEnabled(true);
    previous_->setObjectName("loomAiPreviousMatch");
    next_->setObjectName("loomAiNextMatch");
    counter_->setObjectName("loomAiFindCount");
    row->addWidget(outline_, 1);
    row->addWidget(query_, 2);
    row->addWidget(counter_);
    row->addWidget(previous_);
    row->addWidget(next_);
    connect(query_, &QLineEdit::textChanged, this, [this] { search(true); });
    connect(query_, &QLineEdit::returnPressed, this, [this] { step(1); });
    connect(previous_, &QPushButton::clicked, this, [this] { step(-1); });
    connect(next_, &QPushButton::clicked, this, [this] { step(1); });
    for (const int direction : {-1, 1}) {
        auto* shortcut = new QShortcut(direction > 0 ? QKeySequence::FindNext : QKeySequence::FindPrevious, this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, direction]{ step(direction); });
    }
    connect(outline_, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        reveal(outline_->itemData(index).toString());
    });
    updateCounter();
}

void TranscriptNavigation::reveal(const QString& id)
{
    const int index = outline_->findData(id);
    if (index < 0 || !entries_[index].body) return;
    query_->clear();
    scrollToEntry(id);
}

bool TranscriptNavigation::scrollToEntry(const QString& id, bool keepVisiblePosition)
{
    const int index = outline_->findData(id);
    if (index < 0 || !entries_[index].body) return false;
    outline_->setCurrentIndex(index);
    anchored_ = id;
    auto* body = entries_[index].body.data();
    if (keepVisiblePosition) {
        const int top = body->mapTo(scroll_->widget(), QPoint()).y() - scroll_->verticalScrollBar()->value();
        if (top < scroll_->viewport()->height() && top + body->height() > 0) {
            jumped_();
            return true;
        }
    }
    jump(body, 0);
    return true;
}

void TranscriptNavigation::focusQuery()
{
    if (selected_ >= 0) showMatch(selected_, false);
    query_->setFocus();
    query_->selectAll();
}

bool TranscriptNavigation::holdingPosition() const { return isVisible() && !anchored_.isEmpty(); }

void TranscriptNavigation::clearHighlight()
{
    if (auto* browser = qobject_cast<QTextBrowser*>(marked_.data())) browser->setExtraSelections({});
    else if (auto* label = qobject_cast<QLabel*>(marked_.data())) label->setSelection(0, 0);
    else if (auto* plan = qobject_cast<PlanChecklist*>(marked_.data())) plan->clearHighlight();
    marked_.clear();
}

void TranscriptNavigation::resetConversation()
{
    clearHighlight();
    entries_.clear();
    matches_.clear();
    selected_ = -1;
    anchored_.clear();
    query_->clear();
    outline_->clear();
    updateCounter();
}

void TranscriptNavigation::replaceEntries(QVector<TranscriptEntry> entries)
{
    const int oldOffset = selected_ >= 0 ? matches_[selected_].offset : -1;
    const auto oldAnchor = anchored_;
    clearHighlight();
    entries_ = std::move(entries);
    outline_->clear();
    for (const auto& entry : entries_) {
        auto preview = entry.text.left(140).simplified();
        if (preview.size() > 65) preview = preview.left(64) + QChar(0x2026);
        outline_->addItem((entry.question ? tr("问 · %1") : tr("答 · %1")).arg(preview), entry.id);
    }
    outline_->setCurrentIndex(outline_->findData(oldAnchor));
    search(false);
    if (oldOffset >= 0) {
        for (int i = 0; i < matches_.size(); ++i) {
            const auto& hit = matches_[i];
            if (entries_[hit.entry].id == oldAnchor && hit.offset == oldOffset) {
                showMatch(i, false);
                return;
            }
        }
    }
    if (!matches_.isEmpty()) showMatch(0, false);
    else if (outline_->currentIndex() >= 0) anchored_ = oldAnchor;
}

void TranscriptNavigation::search(bool edited)
{
    clearHighlight();
    matches_.clear();
    selected_ = -1;
    anchored_.clear();
    if (edited) outline_->setCurrentIndex(-1);
    const QString needle = query_->text();
    for (int i = 0; !needle.isEmpty() && i < entries_.size(); ++i) {
        if (auto* doc = qobject_cast<QTextBrowser*>(entries_[i].body.data())) {
            QTextCursor cursor(doc->document());
            while (!(cursor = doc->document()->find(needle, cursor)).isNull()) matches_.append({i, cursor.selectionStart()});
        } else {
            const auto& text = entries_[i].text;
            int pos = 0;
            while ((pos = text.indexOf(needle, pos, Qt::CaseInsensitive)) >= 0) {
                matches_.append({i, pos});
                pos += needle.size();
            }
        }
    }
    if (edited && !matches_.isEmpty()) showMatch(0, true);
    else updateCounter();
}

void TranscriptNavigation::step(int direction)
{
    if (matches_.isEmpty()) return;
    const int index = selected_ < 0 ? (direction > 0 ? 0 : matches_.size() - 1)
                                    : (selected_ + direction + matches_.size()) % matches_.size();
    showMatch(index, true);
}

void TranscriptNavigation::showMatch(int index, bool navigate)
{
    clearHighlight();
    selected_ = index;
    const auto hit = matches_[index];
    const auto& entry = entries_[hit.entry];
    anchored_ = entry.id;
    outline_->setCurrentIndex(hit.entry);
    if (isHidden()) { updateCounter(); return; }
    marked_ = entry.body;
    int y = 0;
    if (auto* browser = qobject_cast<QTextBrowser*>(marked_.data())) {
        QTextCursor cursor(browser->document());
        cursor.setPosition(hit.offset);
        const auto startRect = browser->cursorRect(cursor);
        cursor.setPosition(hit.offset + query_->text().size(), QTextCursor::KeepAnchor);
        QTextEdit::ExtraSelection mark;
        mark.cursor = cursor;
        mark.format.setBackground(palette().highlight());
        mark.format.setForeground(palette().highlightedText());
        browser->setExtraSelections({mark});
        y = browser->viewport()->mapTo(browser, startRect.topLeft()).y();
    } else if (auto* plan = qobject_cast<PlanChecklist*>(marked_.data())) {
        y = plan->highlight(hit.offset, query_->text().size());
    } else if (auto* label = qobject_cast<QLabel*>(marked_.data())) {
        label->setSelection(hit.offset, query_->text().size());
        if (label->height() > scroll_->viewport()->height()) {
            QTextDocument layout;
            layout.setDefaultFont(label->font());
            layout.setDocumentMargin(0);
            layout.setPlainText(entry.text);
            layout.setTextWidth(label->contentsRect().width());
            const auto block = layout.findBlock(hit.offset);
            if (block.isValid()) {
                const auto blockRect = layout.documentLayout()->blockBoundingRect(block);
                const auto line = block.layout()->lineForTextPosition(hit.offset - block.position());
                if (line.isValid()) y = int(blockRect.top() + line.y());
            }
        }
    }
    if (navigate && marked_) jump(marked_, y);
    updateCounter();
}

void TranscriptNavigation::jump(QWidget* body, int top)
{
    jumped_();
    const int y = body->mapTo(scroll_->widget(), QPoint(0, top)).y();
    scroll_->verticalScrollBar()->setValue(y - 8);
}

void TranscriptNavigation::updateCounter()
{
    previous_->setEnabled(!matches_.isEmpty());
    next_->setEnabled(!matches_.isEmpty());
    counter_->setText(query_->text().isEmpty() ? QString{} : tr("%1/%2").arg(selected_ + 1).arg(matches_.size()));
}
} // namespace loom::ai::ui
