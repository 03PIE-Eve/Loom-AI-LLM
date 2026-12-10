#include "workbench_view.hpp"
#include "composer_menu.hpp"

#include <QPlainTextEdit>
#include <QTextDocument>
#include <algorithm>

namespace loom::ai::ui {

void WorkbenchView::buildDirectoryPresentation()
{
    connect(prompt_->document(), &QTextDocument::contentsChange, this, [this](int start, int removed, int added) {
        if (prompt_->signalsBlocked()) return;
        const auto draft = drafts_.find(activeId_);
        if (draft == drafts_.end()) return;

        auto& mentions = draft->directories;
        const auto retired = std::remove_if(mentions.begin(), mentions.end(), [=](const DirectoryMention& mention) {
            return start + removed > mention.start && start < mention.start + mention.length;
        });
        mentions.erase(retired, mentions.end());
        for (auto& mention : mentions)
            if (start + removed <= mention.start) mention.start += added - removed;
    });
}

void WorkbenchView::chooseDirectoryMention(int start, const QString& relative, const QString& mention)
{
    if (!fileScope_.available || fileScope_.workspaceId.isEmpty() || fileScope_.root.identity.isEmpty() ||
        (mention != directoryReferenceText(relative) && mention != directoryReferenceText(relative, false, true))) return;
    auto& draft = drafts_[activeId_];
    if (draft.text.mid(start, mention.size()) != mention) return;
    draft.directories.append({start, mention.size(), {fileScope_.workspaceId, fileScope_.root, relative}});
    ++draft.revision;
    updateDirectoryDraftHighlights();
}

void WorkbenchView::updateDirectoryCompletionAvailability()
{
    composerMenu_->setDirectoriesAvailable(!historyRequired_ && !historyLoading_ && fileScope_.available &&
        !fileScope_.workspaceId.isEmpty() && !fileScope_.root.path.isEmpty() && !fileScope_.root.identity.isEmpty());
}

void WorkbenchView::updateDirectoryDraftHighlights()
{
    QList<QTextEdit::ExtraSelection> selections;
    const auto draft = drafts_.find(activeId_);
    if (draft != drafts_.end()) {
        const auto& text = draft->text;
        auto& mentions = draft->directories;
        const auto retired = std::remove_if(mentions.begin(), mentions.end(), [&](const DirectoryMention& mention) {
            const int end = mention.start + mention.length;
            return mention.start < 0 || end > text.size() ||
                (mention.start > 0 && !text.at(mention.start - 1).isSpace()) ||
                (end < text.size() && !text.at(end).isSpace());
        });
        mentions.erase(retired, mentions.end());
        for (const auto& mention : mentions) {
            QTextEdit::ExtraSelection selection;
            selection.cursor = QTextCursor(prompt_->document());
            selection.cursor.setPosition(mention.start);
            selection.cursor.setPosition(mention.start + mention.length, QTextCursor::KeepAnchor);
            selection.format.setBackground(prompt_->palette().alternateBase());
            selection.format.setFontUnderline(true);
            selections.append(std::move(selection));
        }
    }
    prompt_->setExtraSelections(selections);
}

void WorkbenchView::setDirectoryCandidates(quint64 request, const QStringList& directories)
{
    composerMenu_->setDirectoryCandidates(request, directories);
}

QVector<WorkspaceDirectoryReference> WorkbenchView::submittedDirectories(const QString& origin, const QString& submissionId) const
{
    const auto submission = submissions_.constFind(origin);
    return submission != submissions_.cend() && submission->id == submissionId
        ? submission->directories : QVector<WorkspaceDirectoryReference>{};
}

} // namespace loom::ai::ui
