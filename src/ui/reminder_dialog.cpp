#include "reminder_dialog.hpp"
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QUuid>
#include <QVBoxLayout>
#include <limits>

namespace loom::ai::ui {
namespace {
QString localTime(qint64 time) { return QDateTime::fromMSecsSinceEpoch(time, Qt::LocalTime).toString("yyyy-MM-dd HH:mm:ss"); }
}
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
    first_ = new QDateTimeEdit(QDateTime::currentDateTime().addSecs(300), form_);
    first_->setObjectName("loomAiReminderFirst");
    first_->setCalendarPopup(true);
    first_->setDisplayFormat("yyyy-MM-dd HH:mm:ss");
    fields->addRow(tr("首次本地时间"), first_);
    interval_ = new QSpinBox(form_);
    interval_->setObjectName("loomAiReminderInterval");
    interval_->setRange(0, std::numeric_limits<int>::max());
    interval_->setSpecialValueText(tr("仅一次"));
    interval_->setSuffix(tr(" 分钟"));
    fields->addRow(tr("重复间隔"), interval_);
    create_ = new QPushButton(tr("创建提醒"), form_);
    create_->setObjectName("loomAiCreateReminder");
    fields->addRow({}, create_);
    layout->addWidget(form_);
    layout->addWidget(new QLabel(tr("本会话日程"), this));
    schedules_ = new QListWidget(this);
    schedules_->setObjectName("loomAiReminderSchedules");
    layout->addWidget(schedules_, 1);
    cancel_ = new QPushButton(tr("取消选中的提醒"), this);
    cancel_->setObjectName("loomAiCancelReminder");
    layout->addWidget(cancel_);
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
    connect(first_, &QDateTimeEdit::dateTimeChanged, this, changed);
    connect(interval_, QOverload<int>::of(&QSpinBox::valueChanged), this, changed);
    connect(schedules_, &QListWidget::currentRowChanged, this, &ReminderDialog::selectSchedule);
    connect(inbox_, &QListWidget::currentRowChanged, this, &ReminderDialog::selectInbox);
    connect(create_, &QPushButton::clicked, this, [this] {
        const auto at = first_->dateTime().toMSecsSinceEpoch();
        if (at <= QDateTime::currentMSecsSinceEpoch()) { status(tr("请选择未来的本地时间")); return; }
        if (prompt_->toPlainText().size() > 4096) { status(tr("提示内容最多 4096 个字符")); return; }
        if (requestId_.isEmpty()) requestId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        emit createRequested(requestId_, title_->text().trimmed(), prompt_->toPlainText(), at, qint64(interval_->value()) * 60000);
    });
    connect(cancel_, &QPushButton::clicked, this, [this] {
        if (auto* row = schedules_->currentItem()) emit cancelRequested(row->data(Qt::UserRole).toString());
    });
    connect(draft_, &QPushButton::clicked, this, [this] {
        if (auto* row = inbox_->currentItem()) emit draftRequested(row->data(Qt::UserRole).toString(), row->data(Qt::UserRole + 1).toLongLong());
    });
    updateForm(); selectInbox(); selectSchedule();
}
void ReminderDialog::updateForm()
{
    create_->setEnabled(available_ && !title_->text().trimmed().isEmpty() && !prompt_->toPlainText().trimmed().isEmpty());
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
    cancel_->setEnabled(available_ && row && row->data(Qt::UserRole + 1).toBool());
}
void ReminderDialog::status(const QString& text) { status_->setText(text); }
void ReminderDialog::created() { title_->clear(); prompt_->clear(); status(tr("提醒已创建")); }

void ReminderDialog::display(bool service, const QVector<loom_ai::ports::ReminderEntry>& entries, const QVector<ReminderMessage>& received)
{
    available_ = service;
    form_->setEnabled(service);
    const QString selected = schedules_->currentItem() ? schedules_->currentItem()->data(Qt::UserRole).toString() : QString{};
    const auto* selectedMessage = inbox_->currentItem();
    const auto id = selectedMessage ? selectedMessage->data(Qt::UserRole).toString() : QString{};
    const auto occurrence = selectedMessage ? selectedMessage->data(Qt::UserRole + 1).toLongLong() : 0;
    const QSignalBlocker scheduleBlock(schedules_), inboxBlock(inbox_);
    schedules_->clear();
    for (const auto& entry : entries) {
        const auto& definition = entry.definition;
        const auto schedule = definition.intervalMs ? tr("每 %1 分钟").arg(definition.intervalMs / 60000) : tr("仅一次");
        QString state;
        if (entry.cancelled) state = tr("已取消");
        else if (entry.pendingAtUtcMs) state = tr("等待投递 · %1").arg(localTime(entry.pendingAtUtcMs));
        else if (entry.nextAtUtcMs) state = tr("下次 %1").arg(localTime(entry.nextAtUtcMs));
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
    selectInbox(); selectSchedule(); updateForm();
}
}
