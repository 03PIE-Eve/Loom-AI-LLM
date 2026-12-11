#include "workbench_view.hpp"
#include "reminder_schedule_editor.hpp"

#include <QCheckBox>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimeZone>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>

namespace loom::ai::ui {
namespace {
namespace ports = loom_ai::ports;

QString localTime(qint64 value)
{
    return QDateTime::fromMSecsSinceEpoch(value, Qt::LocalTime).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString reviewTime(qint64 value)
{
    return WorkbenchView::tr("%1（本机时间）\n%2")
        .arg(localTime(value), QDateTime::fromMSecsSinceEpoch(value, Qt::UTC).toString(Qt::ISODateWithMs));
}

QLabel* plainValue(QWidget* owner, const char* name, const QString& text = {})
{
    auto* label = new QLabel(text, owner);
    label->setObjectName(QString::fromLatin1(name));
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

qint64 confirmationDeadline(const WorkflowScheduleDraft& draft)
{
    return draft.rule ? draft.expiresAtUtcMs : draft.dueAtUtcMs;
}

} // namespace

void WorkbenchView::setWorkflowScheduleAccess(bool manage, bool once, bool recurring)
{
    const bool changed = workflowScheduleOnce_ != once || workflowScheduleRecurring_ != recurring;
    workflowScheduleManage_ = manage;
    workflowScheduleOnce_ = once;
    workflowScheduleRecurring_ = recurring;
    if (changed) closeWorkflowScheduleEditor();
    if (!manage) closeWorkflowSchedules();
    updateWorkflowScheduleControls();
}

bool WorkbenchView::canScheduleTemplate() const
{
    return (workflowScheduleOnce_ || workflowScheduleRecurring_) && !activeId_.isEmpty() && canLaunchWorkflow();
}

bool WorkbenchView::workflowScheduleOwnerCurrent(const QString& conversation, const QString& workspace) const
{
    return !conversation.isEmpty() && conversation == activeId_ && transcriptSession_ == activeId_ &&
        !historyRequired_ && !historyLoading_ && !archivedSessions_->isChecked() && !delegatedReviewPage_ &&
        historyImageScope_ && !historyImageScope_->archived && historyImageScope_->conversation == conversation &&
        historyImageScope_->workspace == workspace && (allWorkspaces_ || selectedWorkspace_ == workspace);
}

void WorkbenchView::updateWorkflowScheduleControls()
{
    if (!workflowSchedulesButton_) return;
    const bool manage = workflowScheduleManage_ && !activeId_.isEmpty();
    workflowSchedulesButton_->setVisible(manage);
    const bool current = manage && historyImageScope_ && workflowScheduleOwnerCurrent(activeId_, historyImageScope_->workspace);
    workflowSchedulesButton_->setEnabled(current);
    if (workflowScheduleRows_ && workflowScheduleRevoke_) {
        const auto* row = workflowScheduleRows_->currentItem();
        workflowScheduleRevoke_->setEnabled(current && row && row->data(Qt::UserRole + 1).toBool());
    }
    if (workflowScheduleAction_) {
        const bool available = (workflowScheduleOnce_ || workflowScheduleRecurring_) && !activeId_.isEmpty();
        workflowScheduleAction_->setVisible(available);
        workflowScheduleAction_->setEnabled(canScheduleTemplate() && workflowScheduleAction_->property("fieldsReady").toBool());
    }
}

void WorkbenchView::openWorkflowScheduleEditor(const ports::WorkflowTemplateDefinition& definition,
                                               QVector<ports::WorkflowTextField> fields)
{
    if (!workflowForm_ || !canScheduleTemplate() || workflowScheduleEditor_) return;
    const auto scope = *historyImageScope_;
    auto* dialog = new QDialog(workflowForm_.data());
    workflowScheduleEditor_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiWorkflowScheduleEditor"));
    dialog->setWindowTitle(tr("预约工作流"));
    dialog->resize(505, 335);
    auto* layout = new QVBoxLayout(dialog);
    auto* schedule = new ReminderScheduleEditor(dialog, ReminderScheduleEditor::Mode::TemplateWorkflow);
    schedule->setFixedAvailable(workflowScheduleOnce_);
    schedule->setCalendarAvailable(workflowScheduleRecurring_);
    if (!workflowScheduleOnce_) {
        const auto zone = QTimeZone::systemTimeZoneId();
        const auto local = zone.isEmpty() ? QStringLiteral("UTC") : QString::fromLatin1(zone);
        schedule->setSchedule(0, 0, ports::ReminderCalendarRule{ports::ReminderCalendarKind::Daily, local, 9, 0});
    }
    layout->addWidget(schedule);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* maxRuns = new QSpinBox(dialog);
    maxRuns->setObjectName(QStringLiteral("loomAiWorkflowScheduleMaxRuns"));
    maxRuns->setRange(1, (std::numeric_limits<int>::max)());
    maxRuns->setValue(2);
    form->addRow(tr("最多执行次数"), maxRuns);
    auto* expires = new QDateTimeEdit(QDateTime::currentDateTime().addSecs(3900), dialog);
    expires->setObjectName(QStringLiteral("loomAiWorkflowScheduleExpires"));
    expires->setCalendarPopup(true);
    expires->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    form->addRow(tr("许可到期（本机时间）"), expires);
    auto* error = plainValue(dialog, "loomAiWorkflowScheduleError");
    error->hide();
    layout->addWidget(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* review = buttons->addButton(tr("核对预约…"), QDialogButtonBox::ActionRole);
    review->setObjectName(QStringLiteral("loomAiWorkflowScheduleReviewButton"));
    review->setAutoDefault(false);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (workflowScheduleEditor_ != dialog) return;
        invalidateWorkflowScheduleApproval();
        workflowScheduleEditor_.clear();
    });
    const auto update = [schedule, maxRuns, countLabel = form->labelForField(maxRuns), error, review] {
        const bool recurring = !schedule->isFixed();
        maxRuns->setVisible(recurring);
        countLabel->setVisible(recurring);
        error->hide();
        review->setEnabled(schedule->canSubmitMode());
    };
    connect(schedule, &ReminderScheduleEditor::changed, dialog, update);
    connect(maxRuns, QOverload<int>::of(&QSpinBox::valueChanged), dialog, update);
    connect(expires, &QDateTimeEdit::dateTimeChanged, dialog, update);
    update();
    connect(review, &QPushButton::clicked, dialog, [this, dialog, schedule, maxRuns, expires, error, scope, definition,
                                                  fields = std::move(fields)] {
        if (workflowScheduleEditor_ != dialog || !dialog->isVisible() || !canScheduleTemplate() ||
            !workflowScheduleOwnerCurrent(scope.conversation, scope.workspace) || !hasWorkflowTemplate(definition.id)) return;
        const auto issue = schedule->validationError();
        const auto rule = schedule->isFixed() ? std::optional<ports::ReminderCalendarRule>{} : schedule->rule();
        const auto due = rule ? 0 : schedule->firstAtUtcMs();
        const auto deadline = expires->dateTime().toMSecsSinceEpoch();
        QString failure = issue;
        if (failure.isEmpty() && deadline <= std::max(due, QDateTime::currentMSecsSinceEpoch()))
            failure = rule ? tr("请选择将来的许可到期时间。") : tr("许可到期时间必须晚于执行时间。");
        if (failure.isEmpty() && rule && !QTimeZone(rule->timeZone.toLatin1()).isValid())
            failure = tr("请选择可用的 IANA 时区。");
        if (!failure.isEmpty()) {
            error->setText(failure);
            error->show();
            return;
        }
        const WorkflowScheduleDraft draft{definition.id, modelSettings_.provider, modelSettings_.model,
            modelSettings_.endpoint, fields, due, deadline, rule, rule ? maxRuns->value() : 1};
        openWorkflowScheduleApproval(scope.conversation, scope.workspace, definition, draft);
    });
    dialog->open();
}

void WorkbenchView::openWorkflowScheduleApproval(const QString& conversation, const QString& workspace,
                                                 const ports::WorkflowTemplateDefinition& definition, WorkflowScheduleDraft draft)
{
    if (!workflowScheduleEditor_ || workflowScheduleApproval_) return;
    auto* dialog = new QDialog(workflowScheduleEditor_.data());
    workflowScheduleApproval_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiWorkflowScheduleReviewDialog"));
    dialog->setWindowTitle(tr("核对工作流预约"));
    dialog->resize(560, 565);
    auto* layout = new QVBoxLayout(dialog);
    auto* form = new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    layout->addLayout(form, 1);
    const auto workspaceItem = std::find_if(workspaces_.cbegin(), workspaces_.cend(), [&](const auto& item) { return item.id == workspace; });
    const auto workspaceLabel = workspaceItem != workspaces_.cend() ? workspaceItem->title
        : workspace.isEmpty() ? tr("未分配工作区") : workspace;
    form->addRow(tr("工作流"), plainValue(dialog, "loomAiWorkflowScheduleReviewTemplate", definition.label + '\n' + draft.templateId));
    form->addRow(tr("原会话"), plainValue(dialog, "loomAiWorkflowScheduleReviewConversation", title_->text()));
    form->addRow(tr("工作区"), plainValue(dialog, "loomAiWorkflowScheduleReviewWorkspace", workspaceLabel));
    form->addRow(tr("模型"), plainValue(dialog, "loomAiWorkflowScheduleReviewModel", draft.model));
    form->addRow(tr("模型地址"), plainValue(dialog, "loomAiWorkflowScheduleReviewEndpoint", draft.endpoint));
    if (draft.rule) {
        const auto calendar = calendarLabel(*draft.rule);
        form->addRow(tr("执行规则"), plainValue(dialog, "loomAiWorkflowScheduleReviewRule", calendar.summary));
        form->addRow(tr("时区"), plainValue(dialog, "loomAiWorkflowScheduleReviewZone", calendar.zone));
    } else {
        form->addRow(tr("执行规则"), plainValue(dialog, "loomAiWorkflowScheduleReviewRule", tr("一次")));
        form->addRow(tr("到期时间"), plainValue(dialog, "loomAiWorkflowScheduleReviewDue", reviewTime(draft.dueAtUtcMs)));
    }
    form->addRow(tr("最多执行次数"), plainValue(dialog, "loomAiWorkflowScheduleReviewMaxRuns", QString::number(draft.maxRuns)));
    form->addRow(tr("许可到期"), plainValue(dialog, "loomAiWorkflowScheduleReviewExpires", reviewTime(draft.expiresAtUtcMs)));
    for (int i = 0; i < draft.fields.size(); ++i) {
        const auto& field = draft.fields.at(i);
        auto* text = new QPlainTextEdit(dialog);
        text->setObjectName(QStringLiteral("loomAiWorkflowScheduleReviewInput_") + field.id);
        text->setPlainText(field.text);
        text->setReadOnly(true);
        text->setMinimumHeight(65);
        form->addRow(definition.fields.at(i).label, text);
    }
    layout->addWidget(plainValue(dialog, "loomAiWorkflowScheduleConsent",
        tr("到期后，工作流会使用上面的文字和模型运行。可在本会话的工作流预约中撤销许可。")));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* confirm = buttons->addButton(tr("批准并预约"), QDialogButtonBox::AcceptRole);
    confirm->setObjectName(QStringLiteral("loomAiWorkflowScheduleConfirm"));
    confirm->setAutoDefault(false);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (workflowScheduleApproval_ == dialog) workflowScheduleApproval_.clear();
    });
    auto* expiration = new QTimer(dialog);
    expiration->setSingleShot(true);
    expiration->setTimerType(Qt::PreciseTimer);
    const auto expire = [this, dialog, expiration, deadline = confirmationDeadline(draft)] {
        if (workflowScheduleApproval_ != dialog) return;
        const auto remaining = deadline - QDateTime::currentMSecsSinceEpoch();
        if (remaining <= 0) invalidateWorkflowScheduleApproval();
        else expiration->start(int(std::min<qint64>(remaining, (std::numeric_limits<int>::max)())));
    };
    connect(expiration, &QTimer::timeout, dialog, expire);
    connect(confirm, &QPushButton::clicked, dialog, [this, dialog, conversation, workspace, draft = std::move(draft)] {
        if (workflowScheduleApproval_ != dialog || !dialog->isVisible() || !canScheduleTemplate() ||
            !workflowScheduleOwnerCurrent(conversation, workspace) || !hasWorkflowTemplate(draft.templateId) ||
            (draft.rule ? !workflowScheduleRecurring_ : !workflowScheduleOnce_) ||
            draft.provider != modelSettings_.provider || draft.model != modelSettings_.model || draft.endpoint != modelSettings_.endpoint ||
            confirmationDeadline(draft) <= QDateTime::currentMSecsSinceEpoch()) return;
        workflowScheduleApproval_.clear();
        dialog->accept();
        closeWorkflowScheduleEditor();
        Q_EMIT workflowScheduleRequested(conversation, workspace, draft);
        openWorkflowSchedules();
    });
    dialog->open();
    expire();
}

void WorkbenchView::invalidateWorkflowScheduleApproval()
{
    if (auto* review = workflowScheduleApproval_.data()) {
        workflowScheduleApproval_.clear();
        review->reject();
    }
}

void WorkbenchView::closeWorkflowScheduleEditor()
{
    invalidateWorkflowScheduleApproval();
    if (auto* dialog = workflowScheduleEditor_.data()) {
        workflowScheduleEditor_.clear();
        dialog->reject();
    }
}

void WorkbenchView::openWorkflowSchedules()
{
    if (!workflowScheduleManage_ || !historyImageScope_ || !workflowScheduleOwnerCurrent(activeId_, historyImageScope_->workspace)) return;
    if (workflowSchedulesDialog_) {
        workflowSchedulesDialog_->raise();
        workflowSchedulesDialog_->activateWindow();
        return;
    }
    const auto scope = *historyImageScope_;
    auto* dialog = new QDialog(this);
    workflowSchedulesDialog_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiWorkflowSchedulesDialog"));
    dialog->setWindowTitle(tr("工作流预约"));
    dialog->resize(555, 350);
    auto* layout = new QVBoxLayout(dialog);
    auto* rows = new QListWidget(dialog);
    workflowScheduleRows_ = rows;
    rows->setObjectName(QStringLiteral("loomAiWorkflowScheduleRows"));
    rows->setWordWrap(true);
    layout->addWidget(rows, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* revoke = buttons->addButton(tr("撤销选中的预约"), QDialogButtonBox::ActionRole);
    workflowScheduleRevoke_ = revoke;
    revoke->setObjectName(QStringLiteral("loomAiWorkflowScheduleRevoke"));
    revoke->setToolTip(tr("停止关联的运行和后续预约，已保存的报告仍可查看。"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (workflowSchedulesDialog_ != dialog) return;
        workflowSchedulesDialog_.clear();
        workflowScheduleRows_.clear();
        workflowScheduleRevoke_.clear();
    });
    connect(rows, &QListWidget::currentItemChanged, dialog, [this] { updateWorkflowScheduleControls(); });
    connect(revoke, &QPushButton::clicked, dialog, [this, scope, dialog, rows, revoke] {
        const auto* current = rows->currentItem();
        if (workflowSchedulesDialog_ != dialog || !dialog->isVisible() || !revoke->isEnabled() || !workflowScheduleManage_ ||
            !workflowScheduleOwnerCurrent(scope.conversation, scope.workspace) || !current || !current->data(Qt::UserRole + 1).toBool()) return;
        Q_EMIT workflowScheduleCancelRequested(scope.conversation, scope.workspace, current->data(Qt::UserRole).toString());
    });
    updateWorkflowScheduleControls();
    dialog->show();
    Q_EMIT workflowSchedulesRequested(scope.conversation, scope.workspace);
}

void WorkbenchView::showWorkflowSchedules(const QString& conversation, const QString& workspace,
                                          const QVector<WorkflowScheduleRow>& records)
{
    if (!workflowScheduleRows_ || !workflowSchedulesDialog_ || !workflowSchedulesDialog_->isVisible() ||
        !workflowScheduleManage_ || !workflowScheduleOwnerCurrent(conversation, workspace)) return;
    auto* list = workflowScheduleRows_.data();
    const auto* current = list->currentItem();
    const auto selected = current ? current->data(Qt::UserRole).toString() : QString{};
    const QSignalBlocker updates(list);
    list->clear();
    for (const auto& row : records) {
        QStringList description{tr("%1 · %2").arg(row.templateLabel, row.status)};
        if (row.rule) {
            const auto timing = calendarLabel(*row.rule);
            description.append(tr("%1（%2） · %3/%4 次").arg(timing.summary, timing.zone)
                .arg(row.admittedRuns).arg(row.maxRuns));
        }
        if (row.nextAtUtcMs > 0) description.append(tr("%1（本机时间）").arg(localTime(row.nextAtUtcMs)));
        auto* item = new QListWidgetItem(description.join('\n'), list);
        item->setData(Qt::UserRole, row.id);
        item->setData(Qt::UserRole + 1, row.cancellable);
        if (row.id == selected) list->setCurrentItem(item);
    }
    if (!list->currentItem() && list->count()) list->setCurrentRow(0);
    updateWorkflowScheduleControls();
}

void WorkbenchView::closeWorkflowSchedules()
{
    if (auto* dialog = workflowSchedulesDialog_.data()) {
        workflowSchedulesDialog_.clear();
        workflowScheduleRows_.clear();
        workflowScheduleRevoke_.clear();
        dialog->reject();
    }
}

} // namespace loom::ai::ui
