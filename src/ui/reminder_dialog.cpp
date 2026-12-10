#include "reminder_dialog.hpp"
#include <QCheckBox>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QTimeZone>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QUuid>
#include <QVBoxLayout>
#include <utility>

namespace loom::ai::ui {
using loom_ai::ports::ReminderCalendarEntry;
using loom_ai::ports::ReminderEdit;
using loom_ai::ports::ReminderTiming;

namespace {
QString localTime(qint64 time) { return QDateTime::fromMSecsSinceEpoch(time, Qt::LocalTime).toString("yyyy-MM-dd HH:mm:ss"); }
}

class ReminderEditDialog final : public QDialog {
public:
    using Submit = std::function<void(ReminderCalendarEntry, ReminderEdit)>;
    ReminderEditDialog(ReminderCalendarEntry expected, bool calendarAvailable, QWidget* parent, Submit submit)
        : QDialog(parent), expected_(std::move(expected))
    {
        setObjectName("loomAiReminderEditDialog");
        setWindowTitle(tr("编辑提醒"));
        setAttribute(Qt::WA_DeleteOnClose);
        auto* layout = new QFormLayout(this);
        title_ = new QLineEdit(expected_.entry.definition.title, this);
        title_->setObjectName("loomAiReminderEditTitle");
        title_->setMaxLength(160);
        prompt_ = new QPlainTextEdit(expected_.entry.definition.prompt, this);
        prompt_->setObjectName("loomAiReminderEditPrompt");
        prompt_->setMaximumHeight(96);
        layout->addRow(tr("标题"), title_);
        layout->addRow(tr("提示内容"), prompt_);
        changeTiming_ = new QCheckBox(tr("更改执行时间或重复规则"), this);
        changeTiming_->setObjectName("loomAiReminderEditTiming");
        layout->addRow(changeTiming_);
        schedule_ = new ReminderScheduleEditor(this);
        schedule_->setCalendarAvailable(calendarAvailable);
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto& row = expected_.entry;
        schedule_->setSchedule(row.nextAtUtcMs > now ? row.nextAtUtcMs : 0, row.definition.intervalMs, expected_.calendar);
        layout->addRow(schedule_);
        status_ = new QLabel(this);
        status_->setObjectName("loomAiReminderEditStatus");
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        layout->addRow(status_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        save_ = buttons->button(QDialogButtonBox::Save);
        save_->setObjectName("loomAiSaveReminderEdit");
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        layout->addRow(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        const auto changed = [this] { updateSubmission(); };
        connect(title_, &QLineEdit::textChanged, this, changed);
        connect(prompt_, &QPlainTextEdit::textChanged, this, changed);
        connect(changeTiming_, &QCheckBox::toggled, this, changed);
        connect(schedule_, &ReminderScheduleEditor::changed, this, changed);
        connect(save_, &QPushButton::clicked, this, [this, submit = std::move(submit)] {
            const auto title = title_->text().trimmed();
            const auto prompt = prompt_->toPlainText();
            if (prompt.size() > 4096) { status_->setText(tr("提示内容最多 4096 个字符")); return; }
            ReminderEdit edit{title, prompt, {}};
            if (changeTiming_->isChecked()) {
                const auto issue = schedule_->validationError();
                if (!issue.isEmpty()) { status_->setText(issue); return; }
                if (schedule_->isFixed()) edit.timing = ReminderTiming{schedule_->firstAtUtcMs(), schedule_->intervalMs(), {}};
                else edit.timing = ReminderTiming{0, 0, schedule_->rule()};
            }
            submitting_ = true;
            updateSubmission();
            submit(expected_, std::move(edit));
        });
        updateSubmission();
    }

    QString reminderId() const { return expected_.entry.definition.id; }
    void setAvailability(bool current, bool calendarAvailable)
    {
        if (available_ != current) {
            status_->setText(current ? QString{} : tr("当前提醒无法编辑。请返回日程列表查看状态。"));
            available_ = current;
        }
        schedule_->setCalendarAvailable(calendarAvailable);
        updateSubmission();
    }

    void failed(const QString& text)
    {
        submitting_ = false;
        status_->setText(text);
        updateSubmission();
    }

private:
    void updateSubmission()
    {
        const bool changeTiming = changeTiming_->isChecked();
        schedule_->setVisible(changeTiming);
        save_->setEnabled(available_ && !submitting_ && (!changeTiming || schedule_->canSubmitMode()) &&
                          !title_->text().trimmed().isEmpty() && !prompt_->toPlainText().trimmed().isEmpty());
    }

    const ReminderCalendarEntry expected_;
    QLineEdit* title_;
    QPlainTextEdit* prompt_;
    QCheckBox* changeTiming_;
    ReminderScheduleEditor* schedule_;
    QLabel* status_;
    QPushButton* save_;
    bool available_ = true, submitting_ = false;
};

class ReminderProposalDialog final : public QDialog {
public:
    ReminderProposalDialog(const QString& draft, QWidget* parent) : QDialog(parent)
    {
        setObjectName("loomAiReminderProposalDialog");
        setWindowTitle(tr("用文字管理提醒"));
        setAttribute(Qt::WA_DeleteOnClose);
        resize(520, 340);
        auto* layout = new QVBoxLayout(this);
        notice_ = new QLabel(this);
        notice_->setObjectName("loomAiReminderProposalScope");
        notice_->setTextFormat(Qt::PlainText);
        notice_->setWordWrap(true);
        layout->addWidget(notice_);
        input = new QPlainTextEdit(draft, this);
        input->setObjectName("loomAiReminderProposalInput");
        input->setPlaceholderText(tr("说说要创建、查看、修改或取消的提醒"));
        layout->addWidget(input, 1);
        useExactTime_ = new QCheckBox(tr("指定单次触发时间（UTC）"), this);
        useExactTime_->setObjectName("loomAiReminderProposalUseExactTime");
        layout->addWidget(useExactTime_);
        exactTime_ = new QDateTimeEdit(this);
        exactTime_->setObjectName("loomAiReminderProposalExactTime");
        exactTime_->setAccessibleName(useExactTime_->text());
        exactTime_->setTimeSpec(Qt::UTC);
        exactTime_->setCalendarPopup(true);
        exactTime_->setDisplayFormat("yyyy-MM-dd HH:mm:ss.zzz");
        exactTime_->setDateTime(QDateTime::currentDateTimeUtc().addSecs(300));
        exactTime_->hide();
        layout->addWidget(exactTime_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        send = buttons->addButton(tr("发送给本机模型"), QDialogButtonBox::ActionRole);
        send->setObjectName("loomAiSendReminderProposal");
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(input, &QPlainTextEdit::textChanged, this, [this] { updateSend(); });
        connect(useExactTime_, &QCheckBox::toggled, exactTime_, &QWidget::setVisible);
        updateSend();
    }

    void setDestination(const QString& model, const QString& endpoint)
    {
        notice_->setText(tr("将你的指令、选填的触发时间及本会话提醒的标题与时间发送给本机模型 %1（%2）。更改提醒前会显示具体内容供确认。")
                         .arg(model, endpoint));
    }

    QDateTime exactTime() const { return useExactTime_->isChecked() ? exactTime_->dateTime() : QDateTime{}; }

    QPlainTextEdit* input;
    QPushButton* send;

private:
    void updateSend()
    {
        const auto text = input->toPlainText().trimmed();
        send->setEnabled(!text.isEmpty() && text.size() <= 4096);
    }
    QLabel* notice_;
    QCheckBox* useExactTime_;
    QDateTimeEdit* exactTime_;
};

ReminderDialog::ReminderDialog(QWidget* parent) : QDialog(parent)
{
    setObjectName("loomAiReminderDialog");
    setWindowTitle(tr("会话提醒"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(580, 620);
    auto* layout = new QVBoxLayout(this);
    form_ = new QGroupBox(tr("新建提醒"), this);
    auto* fields = new QFormLayout(form_);
    title_ = new QLineEdit(form_);
    title_->setObjectName("loomAiReminderTitle");
    title_->setMaxLength(160);
    fields->addRow(tr("标题"), title_);
    prompt_ = new QPlainTextEdit(form_);
    prompt_->setObjectName("loomAiReminderPrompt");
    prompt_->setMaximumHeight(72);
    fields->addRow(tr("提示内容"), prompt_);
    schedule_ = new ReminderScheduleEditor(form_);
    fields->addRow(schedule_);
    create_ = new QPushButton(tr("创建提醒"), form_);
    create_->setObjectName("loomAiCreateReminder");
    fields->addRow({}, create_);
    layout->addWidget(form_);
    layout->addWidget(new QLabel(tr("本会话日程"), this));
    schedules_ = new QListWidget(this);
    schedules_->setObjectName("loomAiReminderSchedules");
    layout->addWidget(schedules_, 1);
    auto* scheduleActions = new QHBoxLayout;
    edit_ = new QPushButton(tr("编辑选中的提醒"), this);
    edit_->setObjectName("loomAiEditReminder");
    scheduleActions->addWidget(edit_);
    cancel_ = new QPushButton(tr("取消选中的提醒"), this);
    cancel_->setObjectName("loomAiCancelReminder");
    scheduleActions->addWidget(cancel_);
    proposal_ = new QPushButton(tr("用文字管理…"), this);
    proposal_->setObjectName("loomAiManageReminderByText");
    scheduleActions->addWidget(proposal_);
    layout->addLayout(scheduleActions);
    layout->addWidget(new QLabel(tr("已收到的提醒"), this));
    inbox_ = new QListWidget(this);
    inbox_->setObjectName("loomAiReminderInbox");
    layout->addWidget(inbox_, 1);
    body_ = new QPlainTextEdit(this);
    body_->setObjectName("loomAiReminderBody");
    body_->setReadOnly(true);
    body_->setMaximumHeight(80);
    layout->addWidget(body_);
    status_ = new QLabel(this);
    status_->setObjectName("loomAiReminderStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, this);
    draft_ = actions->addButton(tr("加入草稿"), QDialogButtonBox::ActionRole);
    draft_->setObjectName("loomAiUseReminder");
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto changed = [this] { requestId_.clear(); updateForm(); };
    connect(title_, &QLineEdit::textChanged, this, changed);
    connect(prompt_, &QPlainTextEdit::textChanged, this, changed);
    connect(schedule_, &ReminderScheduleEditor::changed, this, changed);
    connect(schedules_, &QListWidget::currentRowChanged, this, &ReminderDialog::selectSchedule);
    connect(inbox_, &QListWidget::currentRowChanged, this, &ReminderDialog::selectInbox);
    connect(create_, &QPushButton::clicked, this, [this] {
        const auto issue = schedule_->validationError();
        if (!issue.isEmpty()) { status(issue); return; }
        if (prompt_->toPlainText().size() > 4096) { status(tr("提示内容最多 4096 个字符")); return; }
        if (requestId_.isEmpty()) requestId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto title = title_->text().trimmed();
        const auto prompt = prompt_->toPlainText();
        if (schedule_->isFixed())
            emit createRequested(requestId_, title, prompt, schedule_->firstAtUtcMs(), schedule_->intervalMs());
        else
            emit calendarRequested(requestId_, title, prompt, schedule_->rule());
    });
    connect(cancel_, &QPushButton::clicked, this, [this] {
        if (auto* row = schedules_->currentItem()) emit cancelRequested(row->data(Qt::UserRole).toString());
    });
    connect(edit_, &QPushButton::clicked, this, &ReminderDialog::openEditDialog);
    connect(proposal_, &QPushButton::clicked, this, &ReminderDialog::openProposalDialog);
    connect(draft_, &QPushButton::clicked, this, [this] {
        if (auto* row = inbox_->currentItem()) emit draftRequested(row->data(Qt::UserRole).toString(), row->data(Qt::UserRole + 1).toLongLong());
    });
    updateForm(); selectInbox(); selectSchedule(); updateProposalControls();
}
void ReminderDialog::updateForm()
{
    create_->setEnabled(available_ && schedule_->canSubmitMode() && !title_->text().trimmed().isEmpty() && !prompt_->toPlainText().trimmed().isEmpty());
}
void ReminderDialog::selectInbox()
{
    const auto* row = inbox_->currentItem();
    const auto text = row ? row->data(Qt::UserRole + 2).toString() : QString{};
    if (body_->toPlainText() != text) body_->setPlainText(text);
    draft_->setEnabled(row != nullptr);
}
void ReminderDialog::selectSchedule()
{
    const auto* row = schedules_->currentItem();
    const bool active = available_ && row && row->data(Qt::UserRole + 1).toBool();
    cancel_->setEnabled(active);
    edit_->setVisible(available_ && !editable_.isEmpty());
    edit_->setEnabled(active && editable_.contains(row->data(Qt::UserRole).toString()));
}
void ReminderDialog::openEditDialog()
{
    if (editing_) { editing_->raise(); editing_->activateWindow(); return; }
    const auto* row = schedules_->currentItem();
    if (!available_ || !row || !row->data(Qt::UserRole + 1).toBool()) return;
    const auto saved = editable_.constFind(row->data(Qt::UserRole).toString());
    if (saved == editable_.cend()) return;
    auto* dialog = new ReminderEditDialog(saved.value(), calendarAvailable_, this,
        [this](ReminderCalendarEntry expected, ReminderEdit edit) { emit editRequested(std::move(expected), std::move(edit)); });
    editing_ = dialog;
    connect(dialog, &QDialog::finished, this, [this, dialog] { if (editing_ == dialog) editing_.clear(); });
    dialog->open();
}
void ReminderDialog::status(const QString& text) { status_->setText(text); }
void ReminderDialog::created() { title_->clear(); prompt_->clear(); status(tr("提醒已创建")); }
void ReminderDialog::edited()
{
    if (editing_) editing_->accept();
    status(tr("提醒已更新"));
}
void ReminderDialog::editFailed(const QString& text)
{
    if (editing_) editing_->failed(text);
    else status(text);
}

void ReminderDialog::setProposalDestination(const QString& model, const QString& endpoint)
{
    if (model == proposalModel_ && endpoint == proposalEndpoint_) return;
    proposalModel_ = model;
    proposalEndpoint_ = endpoint;
    if (proposalComposer_) proposalComposer_->setDestination(model, endpoint);
    if (proposalReview_) proposalReview_->reject();
    updateProposalControls();
}

void ReminderDialog::setProposalAvailable(bool available)
{
    proposalAvailable_ = available;
    updateProposalControls();
}

void ReminderDialog::setProposalPending(bool pending)
{
    proposalPending_ = pending;
    updateProposalControls();
}

void ReminderDialog::updateProposalControls()
{
    const bool ready = available_ && proposalAvailable_ && !proposalModel_.isEmpty() && !proposalEndpoint_.isEmpty();
    proposal_->setVisible(available_ && proposalAvailable_);
    proposal_->setEnabled(ready && !proposalPending_);
    if (!ready) {
        if (proposalComposer_) proposalComposer_->reject();
        if (proposalReview_) proposalReview_->reject();
    }
}

void ReminderDialog::openProposalDialog()
{
    if (!proposal_->isEnabled()) return;
    if (proposalComposer_) { proposalComposer_->raise(); proposalComposer_->activateWindow(); return; }
    auto* dialog = new ReminderProposalDialog(proposalDraft_, this);
    proposalComposer_ = dialog;
    dialog->setDestination(proposalModel_, proposalEndpoint_);
    connect(dialog->input, &QPlainTextEdit::textChanged, this, [this, dialog] { proposalDraft_ = dialog->input->toPlainText(); });
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (proposalComposer_ == dialog) proposalComposer_.clear();
    });
    connect(dialog->send, &QPushButton::clicked, this, [this, dialog] {
        const auto input = dialog->input->toPlainText().trimmed();
        if (!proposal_->isEnabled() || input.isEmpty() || input.size() > 4096) return;
        const auto exactTime = dialog->exactTime();
        dialog->accept();
        emit proposalRequested(input, exactTime);
    });
    dialog->open();
}

void ReminderDialog::reviewProposal(const QString& action, const QString& exactDetails, std::function<void(bool)> decision)
{
    if (proposalReview_) proposalReview_->reject();
    if (!available_ || !proposalAvailable_ || proposalModel_.isEmpty() || proposalEndpoint_.isEmpty()) {
        decision(false);
        return;
    }
    auto* dialog = new QDialog(this);
    proposalReview_ = dialog;
    dialog->setObjectName("loomAiReminderProposalReview");
    dialog->setWindowTitle(tr("确认提醒变更"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(520, 365);
    auto* layout = new QVBoxLayout(dialog);
    auto* operation = new QLabel(action, dialog);
    operation->setObjectName("loomAiReminderProposalAction");
    operation->setTextFormat(Qt::PlainText);
    operation->setWordWrap(true);
    layout->addWidget(operation);
    auto* details = new QPlainTextEdit(exactDetails, dialog);
    details->setObjectName("loomAiReminderProposalDetails");
    details->setReadOnly(true);
    layout->addWidget(details, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* confirm = buttons->addButton(tr("确认这次变更"), QDialogButtonBox::ActionRole);
    confirm->setObjectName("loomAiConfirmReminderProposal");
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(confirm, &QPushButton::clicked, dialog, &QDialog::accept);
    connect(dialog, &QDialog::finished, this, [this, dialog, decision = std::move(decision)](int result) {
        if (proposalReview_ == dialog) proposalReview_.clear();
        decision(result == QDialog::Accepted);
    });
    dialog->open();
}

void ReminderDialog::display(bool service, bool calendar, const QVector<loom_ai::ports::ReminderEntry>& entries,
                             const QHash<QString, CalendarLabel>& rules, const QVector<ReminderMessage>& received,
                             const QHash<QString, ReminderCalendarEntry>& editable)
{
    available_ = service;
    calendarAvailable_ = service && calendar;
    editable_ = editable;
    schedule_->setCalendarAvailable(calendarAvailable_);
    if (editing_) editing_->setAvailability(service && editable_.contains(editing_->reminderId()), calendarAvailable_);
    form_->setEnabled(service);
    const QString selected = schedules_->currentItem() ? schedules_->currentItem()->data(Qt::UserRole).toString() : QString{};
    const auto* selectedMessage = inbox_->currentItem();
    const auto id = selectedMessage ? selectedMessage->data(Qt::UserRole).toString() : QString{};
    const auto occurrence = selectedMessage ? selectedMessage->data(Qt::UserRole + 1).toLongLong() : 0;
    const QSignalBlocker scheduleBlock(schedules_), inboxBlock(inbox_);
    schedules_->clear();
    for (const auto& entry : entries) {
        const auto& definition = entry.definition;
        const auto cal = rules.constFind(definition.id);
        QString schedule;
        if (cal != rules.cend() && !cal->summary.isEmpty()) schedule = tr("%1 · %2").arg(cal->summary, cal->zone);
        else if (definition.intervalMs) schedule = tr("每 %1 分钟").arg(definition.intervalMs / 60000);
        else schedule = cal != rules.cend() ? tr("仅一次") : tr("首次 %1").arg(localTime(definition.firstAtUtcMs));
        auto stamp = [&](qint64 utcMs) {
            if (cal == rules.cend() || cal->zone.isEmpty()) return localTime(utcMs);
            const QTimeZone zone(cal->zone.toUtf8());
            const auto utc = QDateTime::fromMSecsSinceEpoch(utcMs, Qt::UTC);
            return zone.isValid() ? utc.toTimeZone(zone).toString("yyyy-MM-dd HH:mm t") :
                                    utc.toString("yyyy-MM-dd HH:mm 'UTC'");
        };
        QString state;
        if (entry.cancelled) state = tr("已取消");
        else if (entry.pendingAtUtcMs) state = tr("等待投递 · %1").arg(stamp(entry.pendingAtUtcMs));
        else if (entry.nextAtUtcMs) state = tr("下次 %1").arg(stamp(entry.nextAtUtcMs));
        else state = tr("已完成");
        auto* row = new QListWidgetItem(tr("%1 · %2 · %3").arg(definition.title, schedule, state), schedules_);
        row->setData(Qt::UserRole, definition.id);
        row->setData(Qt::UserRole + 1, !entry.cancelled && (entry.nextAtUtcMs || entry.pendingAtUtcMs));
        if (definition.id == selected) schedules_->setCurrentItem(row);
    }
    inbox_->clear();
    for (const auto& message : received) {
        auto* row = new QListWidgetItem(tr("%1 · %2").arg(message.title, localTime(message.dueAtUtcMs)), inbox_);
        row->setData(Qt::UserRole, message.id);
        row->setData(Qt::UserRole + 1, message.dueAtUtcMs);
        row->setData(Qt::UserRole + 2, message.prompt);
        if (message.id == id && message.dueAtUtcMs == occurrence) inbox_->setCurrentItem(row);
    }
    if (!inbox_->currentItem() && inbox_->count()) inbox_->setCurrentRow(0);
    selectInbox(); selectSchedule(); updateForm(); updateProposalControls();
}
}
