#include "scheduled_workflow_dialog.hpp"
#include "workbench_view.hpp"

#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

namespace loom::ai::ui {
namespace {
QString localTime(qint64 epoch)
{
    return QDateTime::fromMSecsSinceEpoch(epoch, Qt::LocalTime).toString("yyyy-MM-dd HH:mm:ss");
}

QString reviewTime(qint64 epoch)
{
    return QObject::tr("%1（本机时间）\n%2")
        .arg(localTime(epoch), QDateTime::fromMSecsSinceEpoch(epoch, Qt::UTC).toString(Qt::ISODateWithMs));
}

QLabel* valueLabel(const QString& text, const char* name, QWidget* parent)
{
    auto* value = new QLabel(text, parent);
    value->setObjectName(QString::fromLatin1(name));
    value->setTextFormat(Qt::PlainText);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    value->setWordWrap(true);
    return value;
}

QDateTimeEdit* timeEdit(const QDateTime& value, const char* name, QWidget* parent)
{
    auto* field = new QDateTimeEdit(value, parent);
    field->setObjectName(QString::fromLatin1(name));
    field->setDisplayFormat("yyyy-MM-dd HH:mm:ss");
    field->setCalendarPopup(true);
    return field;
}
} // namespace

ScheduledWorkflowDialog::ScheduledWorkflowDialog(const QString& conversation, QWidget* parent)
    : QDialog(parent), conversation_(conversation)
{
    setObjectName("loomAiScheduledWorkflowDialog");
    setWindowTitle(tr("定时摘要"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(560, 470);
    auto* layout = new QVBoxLayout(this);
    form_ = new QGroupBox(tr("新建预约"), this);
    auto* fields = new QFormLayout(form_);
    auto* materialRow = new QHBoxLayout;
    material_ = new QLineEdit(form_);
    material_->setObjectName("loomAiScheduledWorkflowMaterial");
    material_->setReadOnly(true);
    auto* choose = new QPushButton(tr("选择文本…"), form_);
    choose->setObjectName("loomAiScheduledWorkflowChoose");
    materialRow->addWidget(material_, 1);
    materialRow->addWidget(choose);
    fields->addRow(tr("资料"), materialRow);
    prompt_ = new QPlainTextEdit(form_);
    prompt_->setObjectName("loomAiScheduledWorkflowPrompt");
    prompt_->setMaximumHeight(96);
    fields->addRow(tr("摘要指令"), prompt_);
    const auto now = QDateTime::currentDateTime();
    due_ = timeEdit(now.addSecs(300), "loomAiScheduledWorkflowDue", form_);
    expires_ = timeEdit(now.addSecs(3900), "loomAiScheduledWorkflowExpires", form_);
    fields->addRow(tr("执行时间（本机时间）"), due_);
    fields->addRow(tr("许可到期（本机时间）"), expires_);
    review_ = new QPushButton(tr("核对预约…"), form_);
    review_->setObjectName("loomAiScheduledWorkflowReviewButton");
    review_->setAutoDefault(false);
    fields->addRow({}, review_);
    layout->addWidget(form_);

    layout->addWidget(new QLabel(tr("本会话预约"), this));
    rows_ = new QListWidget(this);
    rows_->setObjectName("loomAiScheduledWorkflowRows");
    rows_->setWordWrap(true);
    layout->addWidget(rows_, 1);
    status_ = valueLabel({}, "loomAiScheduledWorkflowStatus", this);
    status_->hide();
    layout->addWidget(status_);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, this);
    cancel_ = actions->addButton(tr("取消选中的预约"), QDialogButtonBox::ActionRole);
    cancel_->setObjectName("loomAiScheduledWorkflowCancel");
    layout->addWidget(actions);

    connect(choose, &QPushButton::clicked, this, [this] {
        auto* picker = new QFileDialog(this, tr("为摘要选择 UTF-8 文本"));
        picker->setObjectName("loomAiScheduledWorkflowPicker");
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setFileMode(QFileDialog::ExistingFile);
        picker->setNameFilters({tr("文本与 Markdown (*.txt *.md *.markdown)"), tr("所有文件 (*)")});
        connect(picker, &QFileDialog::fileSelected, this, [this](const QString& path) {
            if (isVisible() && form_->isEnabled()) material_->setText(path);
        });
        picker->open();
    });
    const auto edited = [this] {
        reviewRequest_.clear();
        showError({});
        updateActions();
    };
    connect(material_, &QLineEdit::textChanged, this, edited);
    connect(prompt_, &QPlainTextEdit::textChanged, this, edited);
    connect(due_, &QDateTimeEdit::dateTimeChanged, this, edited);
    connect(expires_, &QDateTimeEdit::dateTimeChanged, this, edited);
    connect(rows_, &QListWidget::currentRowChanged, this, &ScheduledWorkflowDialog::updateActions);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(review_, &QPushButton::clicked, this, [this] {
        const auto due = due_->dateTime().toMSecsSinceEpoch();
        const auto expires = expires_->dateTime().toMSecsSinceEpoch();
        if (due <= QDateTime::currentMSecsSinceEpoch() || expires <= due) {
            showError(tr("请选择将来的执行时间和更晚的许可到期时间。"));
            return;
        }
        reviewRequest_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        showError({});
        updateActions();
        emit reviewRequested({material_->text(), prompt_->toPlainText(), due, expires, reviewRequest_});
    });
    connect(cancel_, &QPushButton::clicked, this, [this] {
        const auto* row = rows_->currentItem();
        if (row && row->data(Qt::UserRole + 1).toBool())
            emit cancelRequested(row->data(Qt::UserRole).toString());
    });
    updateActions();
}

void ScheduledWorkflowDialog::updateActions()
{
    review_->setEnabled(form_->isEnabled() && reviewRequest_.isEmpty() && !material_->text().isEmpty() &&
                        !prompt_->toPlainText().trimmed().isEmpty());
    const auto* row = rows_->currentItem();
    cancel_->setEnabled(row && row->data(Qt::UserRole + 1).toBool());
}

void ScheduledWorkflowDialog::setRows(const QVector<ScheduledWorkflowRow>& rows)
{
    const auto* current = rows_->currentItem();
    const auto selectedId = current ? current->data(Qt::UserRole).toString() : QString{};
    const QSignalBlocker blocker(rows_);
    rows_->clear();
    for (const auto& row : rows) {
        auto* item = new QListWidgetItem(tr("%1 · %2\n%3 · %4")
            .arg(row.materialName, row.model, localTime(row.dueAtUtcMs), row.status), rows_);
        item->setData(Qt::UserRole, row.id);
        item->setData(Qt::UserRole + 1, row.canCancel);
        if (row.id == selectedId) rows_->setCurrentItem(item);
    }
    if (rows_->currentRow() < 0 && rows_->count()) rows_->setCurrentRow(0);
    updateActions();
}

void ScheduledWorkflowDialog::setCreationAvailable(bool available)
{
    if (form_->isEnabled() == available) return;
    form_->setEnabled(available);
    if (available) updateActions();
    else invalidateReview();
}

void ScheduledWorkflowDialog::invalidateReview()
{
    reviewRequest_.clear();
    updateActions();
}

bool ScheduledWorkflowDialog::completeReview(const QString& requestId)
{
    if (reviewRequest_.isEmpty() || requestId != reviewRequest_) return false;
    reviewRequest_.clear();
    updateActions();
    return true;
}

void ScheduledWorkflowDialog::showError(const QString& text)
{
    status_->setText(text);
    status_->setVisible(!text.isEmpty());
}

void WorkbenchView::setScheduledWorkflowAvailable(bool available)
{
    setScheduledWorkflowAccess(available, available);
}

void WorkbenchView::setScheduledWorkflowAccess(bool manage, bool create)
{
    scheduledWorkflowManage_ = manage;
    scheduledWorkflowCreate_ = manage && create;
    if (!manage) dismissScheduledWorkflows();
    else if (!mayCreateScheduledWorkflow()) retireScheduledWorkflowReview();
    updateScheduledWorkflowAction();
}

bool WorkbenchView::mayCreateScheduledWorkflow() const
{
    return scheduledWorkflowCreate_ && modelSettings_.provider == QStringLiteral("vllm");
}

void WorkbenchView::updateScheduledWorkflowAction()
{
    scheduledWorkflowButton_->setVisible(scheduledWorkflowManage_ && !activeId_.isEmpty() &&
                                         !historyRequired_ && !scheduledWorkflowOwnerArchived_);
    scheduledWorkflowButton_->setEnabled(!historyLoading_);
    if (scheduledWorkflowDialog_) scheduledWorkflowDialog_->setCreationAvailable(mayCreateScheduledWorkflow());
}

bool WorkbenchView::scheduledWorkflowCurrent(const QString& conversation) const
{
    return scheduledWorkflowManage_ && !historyRequired_ && !scheduledWorkflowOwnerArchived_ && isVisible() &&
           !conversation.isEmpty() && conversation == activeId_ && scheduledWorkflowDialog_ && scheduledWorkflowDialog_->isVisible() &&
           scheduledWorkflowDialog_->conversation() == conversation;
}

void WorkbenchView::openScheduledWorkflows()
{
    if (!scheduledWorkflowManage_ || activeId_.isEmpty() || historyLoading_ || historyRequired_ ||
        scheduledWorkflowOwnerArchived_ || !isVisible()) return;
    if (scheduledWorkflowDialog_) return;
    const auto conversation = activeId_;
    auto* dialog = new ScheduledWorkflowDialog(conversation, this);
    scheduledWorkflowDialog_ = dialog;
    dialog->setCreationAvailable(mayCreateScheduledWorkflow());
    connect(dialog, &ScheduledWorkflowDialog::reviewRequested, this, [this, conversation](const ScheduledWorkflowDraft& draft) {
        if (mayCreateScheduledWorkflow() && scheduledWorkflowCurrent(conversation))
            emit scheduledWorkflowReviewRequested(conversation, draft);
    });
    connect(dialog, &ScheduledWorkflowDialog::cancelRequested, this, [this, conversation](const QString& id) {
        if (scheduledWorkflowCurrent(conversation)) emit scheduledWorkflowCancelRequested(conversation, id);
    });
    dialog->open();
    emit scheduledWorkflowsRequested(conversation);
}

void WorkbenchView::showScheduledWorkflows(const QString& conversation, const QVector<ScheduledWorkflowRow>& rows)
{
    if (scheduledWorkflowCurrent(conversation)) scheduledWorkflowDialog_->setRows(rows);
}

void WorkbenchView::showScheduledWorkflowError(const QString& conversation, const QString& requestId, const QString& text)
{
    if (!scheduledWorkflowCurrent(conversation)) return;
    if (!requestId.isEmpty() && !scheduledWorkflowDialog_->completeReview(requestId)) return;
    scheduledWorkflowDialog_->showError(text);
}

void WorkbenchView::showScheduledWorkflowReview(const QString& conversation, const ScheduledWorkflowReview& review)
{
    if (!mayCreateScheduledWorkflow() || !scheduledWorkflowCurrent(conversation) ||
        !scheduledWorkflowDialog_->completeReview(review.requestId)) return;
    if (review.id.isEmpty() || review.materialName.isEmpty() || review.sha256.size() != 64 ||
        review.prompt.trimmed().isEmpty() || review.model.isEmpty() || review.model != modelSettings_.model ||
        review.endpoint.isEmpty() || QUrl(review.endpoint) != QUrl(modelSettings_.endpoint) ||
        review.dueAtUtcMs <= QDateTime::currentMSecsSinceEpoch() || review.expiresAtUtcMs <= review.dueAtUtcMs) {
        scheduledWorkflowDialog_->showError(tr("无法核对该预约。请检查资料、指令和时间后重试。"));
        return;
    }

    auto* dialog = new QDialog(scheduledWorkflowDialog_.data());
    scheduledWorkflowReview_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("loomAiScheduledWorkflowReviewDialog");
    dialog->setWindowTitle(tr("确认定时摘要"));
    dialog->resize(560, 430);
    auto* layout = new QVBoxLayout(dialog);
    layout->addWidget(valueLabel(tr("到期后按本次许可向以下本机模型发送资料快照和摘要指令。"),
                                 "loomAiScheduledWorkflowReviewScope", dialog));
    auto* details = new QFormLayout;
    details->addRow(tr("资料快照"), valueLabel(review.materialName, "loomAiScheduledWorkflowReviewMaterial", dialog));
    details->addRow(tr("SHA-256"), valueLabel(review.sha256, "loomAiScheduledWorkflowReviewSha256", dialog));
    details->addRow(tr("模型"), valueLabel(review.model, "loomAiScheduledWorkflowReviewModel", dialog));
    details->addRow(tr("端点"), valueLabel(review.endpoint, "loomAiScheduledWorkflowReviewEndpoint", dialog));
    details->addRow(tr("执行时间"), valueLabel(reviewTime(review.dueAtUtcMs), "loomAiScheduledWorkflowReviewDue", dialog));
    details->addRow(tr("许可到期"), valueLabel(reviewTime(review.expiresAtUtcMs), "loomAiScheduledWorkflowReviewExpires", dialog));
    auto* prompt = new QPlainTextEdit(review.prompt, dialog);
    prompt->setObjectName("loomAiScheduledWorkflowReviewPrompt");
    prompt->setReadOnly(true);
    prompt->setMaximumHeight(96);
    details->addRow(tr("摘要指令"), prompt);
    layout->addLayout(details);
    if (!review.preview.isEmpty()) {
        auto* preview = new QPlainTextEdit(review.preview, dialog);
        preview->setObjectName("loomAiScheduledWorkflowReviewPreview");
        preview->setReadOnly(true);
        preview->setMaximumHeight(100);
        layout->addWidget(new QLabel(tr("资料快照预览"), dialog));
        layout->addWidget(preview);
    }
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* confirm = actions->addButton(tr("确认预约"), QDialogButtonBox::AcceptRole);
    confirm->setObjectName("loomAiScheduledWorkflowConfirm");
    confirm->setAutoDefault(false);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(confirm, &QPushButton::clicked, this, [this, dialog, conversation, id = review.id, due = review.dueAtUtcMs] {
        if (scheduledWorkflowReview_ != dialog || !mayCreateScheduledWorkflow() || !scheduledWorkflowCurrent(conversation)) return;
        scheduledWorkflowReview_.clear();
        if (due <= QDateTime::currentMSecsSinceEpoch()) {
            scheduledWorkflowDialog_->showError(tr("执行时间已过，请修改预约时间。"));
            dialog->reject();
            return;
        }
        dialog->accept();
        if (mayCreateScheduledWorkflow() && scheduledWorkflowCurrent(conversation))
            emit scheduledWorkflowConfirmRequested(conversation, id);
    });
    dialog->open();
}

void WorkbenchView::retireScheduledWorkflowReview()
{
    const auto review = scheduledWorkflowReview_;
    scheduledWorkflowReview_.clear();
    if (scheduledWorkflowDialog_) scheduledWorkflowDialog_->invalidateReview();
    if (review) review->reject();
}

void WorkbenchView::dismissScheduledWorkflows()
{
    const auto dialog = scheduledWorkflowDialog_;
    retireScheduledWorkflowReview();
    scheduledWorkflowDialog_.clear();
    if (dialog) dialog->reject();
}

} // namespace loom::ai::ui
