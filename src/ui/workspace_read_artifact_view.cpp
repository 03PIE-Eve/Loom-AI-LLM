#include "workbench_view.hpp"
#include "../model/model_gateway.hpp"

#include <loom_ai/workspace_read_artifact.hpp>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTextCodec>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::ai::ui {
namespace {
using loom_ai::ports::maxWorkspaceReadArtifactBytes;
using loom_ai::ports::maxWorkspaceToolResultBytes;

QByteArray digest(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QString displayArtifact(const QByteArray& utf8, const QByteArray& fileSha256)
{
    if (utf8.isEmpty() || utf8.size() > maxWorkspaceReadArtifactBytes || digest(utf8) != fileSha256) return {};
    QTextCodec::ConverterState state;
    auto text = QTextCodec::codecForName("UTF-8")->toUnicode(utf8.constData(), utf8.size(), &state);
    if (state.invalidChars || state.remainingChars || text.contains(QChar::Null)) return {};
    return HistoryExcerpt::displayText(std::move(text));
}

bool validExcerpt(const QString& text)
{
    return !text.isEmpty() && text.isValidUtf16() && text.toUtf8().size() <= maxWorkspaceToolResultBytes;
}

QString selectedExcerpt(const QTextCursor& cursor)
{
    if (!cursor.hasSelection() || cursor.selectionEnd() - cursor.selectionStart() > maxWorkspaceToolResultBytes) return {};
    const auto text = HistoryExcerpt::displayText(cursor.selectedText());
    return validExcerpt(text) ? text : QString{};
}
}

QString WorkspaceReadArtifactExcerpt::textFrom(const QByteArray& utf8) const
{
    if (source.conversation.isEmpty() || source.workspace.isEmpty() || source.archived ||
        start < 0 || length <= 0 || length > maxWorkspaceToolResultBytes) return {};
    const auto display = displayArtifact(utf8, source.fileSha256);
    const auto section = HistoryExcerpt{source.run, start, length}.textFrom(display);
    return validExcerpt(section) && digest(section.toUtf8()) == selectionSha256 ? section : QString{};
}

void WorkbenchView::setWorkspaceReadArtifactAvailable(bool available)
{
    if (workspaceReadArtifactAvailable_ == available) return;
    workspaceReadArtifactAvailable_ = available;
    if (!available) {
        dismissWorkspaceReadArtifact();
        approvalRetainReadArtifact_->setChecked(false);
        const auto origins = drafts_.keys();
        for (const auto& origin : origins)
            if (drafts_.value(origin).readArtifact) revokeHistoryAttachmentApproval(origin);
    }
    approvalRetainReadArtifact_->setVisible(available && approval_.canRetainReadArtifact && !approval_.id.isEmpty());
    updateWorkspaceReadArtifactActions();
    updateControls();
}

bool WorkbenchView::workspaceReadArtifactCurrent(const QString& conversation, const QString& run) const
{
    return !historyRequired_ && !historyLoading_ && !conversation.isEmpty() && !run.isEmpty() &&
        activeId_ == conversation && transcriptSession_ == conversation &&
        std::any_of(messages_.cbegin(), messages_.cend(), [&](const Message& message) {
            return message.kind == Message::Kind::Assistant && message.runId == run && message.hasWorkspaceReadArtifact;
        });
}

bool WorkbenchView::workspaceReadArtifactReferenceCurrent(const WorkspaceReadArtifactReference& source) const
{
    return workspaceReadArtifactAvailable_ && !source.archived && !delegatedReviewPage_ &&
        !(agentAvailable_ && mode_->currentData().toBool()) &&
        modelSettings_.provider == QStringLiteral("vllm") && !modelSettings_.model.isEmpty() &&
        loom_ai::isLocalModelEndpoint(QUrl(modelSettings_.endpoint, QUrl::StrictMode)) &&
        source.routeRevision == historyImageRouteRevision_ && historyAttachmentOwnerMatches(source.conversation, source.workspace) &&
        workspaceReadArtifactCurrent(source.conversation, source.run);
}

bool WorkbenchView::canUseWorkspaceReadArtifact(const WorkspaceReadArtifactReference& source) const
{
    return !running_ && workspaceReadArtifactReferenceCurrent(source);
}

void WorkbenchView::updateWorkspaceReadArtifactActions()
{
    const bool available = workspaceReadArtifactAvailable_ && !historyRequired_ && !historyLoading_ &&
        !activeId_.isEmpty() && transcriptSession_ == activeId_;
    for (auto* button : scroll_->findChildren<QPushButton*>(QStringLiteral("loomAiOpenWorkspaceReadArtifact"))) {
        button->setEnabled(available);
        button->setToolTip(workspaceReadArtifactAvailable_ ? tr("查看保存在本机的原文") : tr("本地原文服务当前不可用"));
    }
}

void WorkbenchView::updateWorkspaceReadArtifactSelection()
{
    if (!workspaceReadArtifactUse_) return;
    const bool allowed = workspaceReadArtifactPreview_ && workspaceReadArtifactPreview_->source &&
        canUseWorkspaceReadArtifact(*workspaceReadArtifactPreview_->source);
    workspaceReadArtifactUse_->setEnabled(allowed && !selectedExcerpt(workspaceReadArtifactText_->textCursor()).isEmpty());
}

void WorkbenchView::requestWorkspaceReadArtifact(const QString& conversation, const QString& run)
{
    if (!workspaceReadArtifactAvailable_ || !workspaceReadArtifactCurrent(conversation, run)) return;
    dismissWorkspaceReadArtifact();
    auto* dialog = new QDialog(this);
    workspaceReadArtifactDialog_ = dialog;
    workspaceReadArtifactPreview_ = WorkspaceReadArtifactPreview{conversation, run};
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiWorkspaceReadArtifact"));
    dialog->setWindowTitle(tr("本地文件原文"));
    dialog->resize(720, 500);
    auto* layout = new QVBoxLayout(dialog);
    auto* status = workspaceReadArtifactStatus_ = new QLabel(tr("正在读取原文…"), dialog);
    status->setObjectName(QStringLiteral("loomAiWorkspaceReadArtifactStatus"));
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* original = workspaceReadArtifactText_ = new QPlainTextEdit(dialog);
    original->setObjectName(QStringLiteral("loomAiWorkspaceReadArtifactText"));
    original->setAccessibleName(tr("本地文件原文"));
    original->setReadOnly(true);
    layout->addWidget(original, 1);
    original->hide();
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* use = workspaceReadArtifactUse_ = actions->addButton(tr("引用选中的节录"), QDialogButtonBox::ActionRole);
    use->setObjectName(QStringLiteral("loomAiUseWorkspaceReadExcerpt"));
    use->setToolTip(tr("直接问答可引用至多 4 KiB 的选中文字，发送前需单独确认"));
    use->setEnabled(false);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(original, &QPlainTextEdit::selectionChanged, this, &WorkbenchView::updateWorkspaceReadArtifactSelection);
    connect(use, &QPushButton::clicked, this, &WorkbenchView::chooseWorkspaceReadArtifactExcerpt);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (workspaceReadArtifactDialog_ != dialog) return;
        workspaceReadArtifactDialog_.clear();
        workspaceReadArtifactPreview_.reset();
        workspaceReadArtifactStatus_ = nullptr;
        workspaceReadArtifactText_ = nullptr;
        workspaceReadArtifactUse_ = nullptr;
    });
    dialog->open();
    emit workspaceReadArtifactRequested(conversation, run);
}

void WorkbenchView::showWorkspaceReadArtifact(const QString& conversation, const QString& run,
                                              const std::optional<WorkspaceReadArtifactReference>& source,
                                              const QByteArray& utf8)
{
    if (!workspaceReadArtifactDialog_ || !workspaceReadArtifactPreview_ || !workspaceReadArtifactPreview_->pending ||
        !workspaceReadArtifactAvailable_ || workspaceReadArtifactPreview_->conversation != conversation ||
        workspaceReadArtifactPreview_->run != run || !workspaceReadArtifactCurrent(conversation, run)) return;
    workspaceReadArtifactPreview_->pending = false;
    const bool ownerMatches = source && source->conversation == conversation && source->run == run && !source->workspace.isEmpty() &&
        !source->name.isEmpty() && source->archived == archivedSessions_->isChecked() &&
        (allWorkspaces_ || source->workspace == selectedWorkspace_) &&
        (!historyImageScope_ || (historyImageScope_->conversation == conversation &&
                                  historyImageScope_->workspace == source->workspace && historyImageScope_->archived == source->archived));
    const auto text = ownerMatches ? displayArtifact(utf8, source->fileSha256) : QString{};
    if (text.isEmpty()) {
        workspaceReadArtifactStatus_->setText(tr("无法验证或读取这份本地原文。"));
        return;
    }
    workspaceReadArtifactPreview_->source = source;
    workspaceReadArtifactStatus_->setText(source->name);
    workspaceReadArtifactText_->setPlainText(text);
    workspaceReadArtifactText_->show();
    updateWorkspaceReadArtifactSelection();
}

void WorkbenchView::dismissWorkspaceReadArtifact()
{
    if (workspaceReadArtifactDialog_) workspaceReadArtifactDialog_->reject();
}

void WorkbenchView::chooseWorkspaceReadArtifactExcerpt()
{
    if (!workspaceReadArtifactPreview_ || !workspaceReadArtifactPreview_->source ||
        !canUseWorkspaceReadArtifact(*workspaceReadArtifactPreview_->source)) return;
    const auto cursor = workspaceReadArtifactText_->textCursor();
    const auto text = selectedExcerpt(cursor);
    if (text.isEmpty()) return;
    const auto source = *workspaceReadArtifactPreview_->source;
    clearComposerAttachment(source.conversation);
    auto& draft = drafts_[source.conversation];
    draft.readArtifact = WorkspaceReadArtifactExcerpt{source, cursor.selectionStart(), cursor.selectionEnd() - cursor.selectionStart(),
                                                       digest(text.toUtf8())};
    draft.readArtifactPreview = text.left(64).simplified();
    draft.historyAttachmentChosenAt = draft.revision;
    if (workspaceReadArtifactDialog_) workspaceReadArtifactDialog_->accept();
    prompt_->setFocus();
    updateControls();
}

std::optional<WorkspaceReadArtifactExcerpt> WorkbenchView::submittedWorkspaceReadArtifact(
    const QString& origin, const QString& submissionId) const
{
    const auto submitted = submissions_.constFind(origin);
    return submitted != submissions_.cend() && submitted->id == submissionId ? submitted->readArtifact : std::nullopt;
}

bool WorkbenchView::workspaceReadArtifactApprovalCurrent(const QString& origin, const QString& submissionId) const
{
    const auto submitted = submissions_.constFind(origin);
    const auto draft = drafts_.constFind(origin);
    return origin == activeId_ && submitted != submissions_.cend() && submitted->id == submissionId &&
        !submitted->historyAttachmentApprovalRevoked && submitted->readArtifact && draft != drafts_.cend() &&
        draft->readArtifact && draft->upload && draft->historyAttachmentChosenAt == submitted->historyAttachmentChosenAt &&
        *submitted->readArtifact == *draft->readArtifact && workspaceReadArtifactReferenceCurrent(submitted->readArtifact->source);
}
} // namespace loom::ai::ui
