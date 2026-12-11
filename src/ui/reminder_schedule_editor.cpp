#include "reminder_schedule_editor.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTimeZone>
#include <limits>

namespace loom::ai::ui {

CalendarLabel calendarLabel(const loom_ai::ports::ReminderCalendarRule& rule)
{
    using loom_ai::ports::ReminderCalendarKind;
    if (rule.kind == ReminderCalendarKind::Cron) return {QObject::tr("Cron %1").arg(rule.expression), rule.timeZone};
    const auto clock = QTime(rule.hour, rule.minute).toString("HH:mm");
    if (rule.kind == ReminderCalendarKind::Daily) return {QObject::tr("每日 %1").arg(clock), rule.timeZone};
    const QStringList labels{QObject::tr("周一"), QObject::tr("周二"), QObject::tr("周三"), QObject::tr("周四"),
        QObject::tr("周五"), QObject::tr("周六"), QObject::tr("周日")};
    QStringList days;
    for (int i = 0; i < labels.size(); ++i)
        if (rule.weekdays & (1u << i)) days.append(labels[i]);
    return {QObject::tr("每周 %1 %2").arg(days.join(QObject::tr("、")), clock), rule.timeZone};
}

ReminderScheduleEditor::ReminderScheduleEditor(QWidget* parent, Mode mode) : QWidget(parent), mode_(mode)
{
    const bool workflow = mode_ != Mode::Reminder;
    const auto name = [mode](const QString& suffix) {
        if (mode == Mode::TemplateWorkflow) return QStringLiteral("loomAiWorkflowSchedule") + suffix;
        return (mode == Mode::Workflow ? QStringLiteral("loomAiScheduledWorkflow") : QStringLiteral("loomAiReminder")) + suffix;
    };
    fields_ = new QFormLayout(this);
    fields_->setContentsMargins(0, 0, 0, 0);
    kind_ = new QComboBox(this);
    kind_->setObjectName(name("Kind"));
    kind_->addItem(workflow ? tr("一次") : tr("一次或固定间隔"), "fixed");
    kind_->addItem(tr("每日"), "daily");
    kind_->addItem(tr("每周"), "weekly");
    kind_->addItem(tr("Cron 表达式"), "cron");
    fields_->addRow(tr("安排方式"), kind_);
    first_ = new QDateTimeEdit(QDateTime::currentDateTime().addSecs(300), this);
    first_->setObjectName(name(workflow ? "Due" : "First"));
    first_->setCalendarPopup(true);
    first_->setDisplayFormat("yyyy-MM-dd HH:mm:ss");
    fields_->addRow(workflow ? tr("执行时间（本机时间）") : tr("首次本地时间"), first_);
    interval_ = new QSpinBox(this);
    interval_->setObjectName(name("Interval"));
    interval_->setRange(0, std::numeric_limits<int>::max());
    interval_->setSpecialValueText(tr("仅一次"));
    interval_->setSuffix(tr(" 分钟"));
    fields_->addRow(tr("重复间隔"), interval_);
    clock_ = new QTimeEdit(QTime(9, 0), this);
    clock_->setObjectName(name("Clock"));
    clock_->setDisplayFormat("HH:mm");
    fields_->addRow(tr("当地时刻"), clock_);

    days_ = new QWidget(this);
    auto* daysLayout = new QHBoxLayout(days_);
    daysLayout->setContentsMargins(0, 0, 0, 0);
    const QStringList names{tr("周一"), tr("周二"), tr("周三"), tr("周四"), tr("周五"), tr("周六"), tr("周日")};
    for (int day = 0; day < 7; ++day) {
        auto* check = new QCheckBox(names.at(day), days_);
        check->setObjectName(name(QString("Day%1").arg(day + 1)));
        connect(check, &QCheckBox::toggled, this, &ReminderScheduleEditor::changed);
        weekdays_[day] = check;
        daysLayout->addWidget(check);
    }
    daysLayout->addStretch();
    fields_->addRow(tr("重复日"), days_);
    cron_ = new QLineEdit(this);
    cron_->setObjectName(name("Cron"));
    cron_->setPlaceholderText(tr("分 时 日 月 星期，例如 0 9 * * 1-5"));
    cron_->setToolTip(tr("使用数字、星号、列表、范围或步长；周日为 0 或 7。日期与星期同时指定时，满足一项即匹配。"));
    fields_->addRow(tr("五字段 Cron"), cron_);
    zone_ = new QComboBox(this);
    zone_->setObjectName(name("Zone"));
    zone_->setEditable(true);
    zone_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    zone_->setMinimumContentsLength(23);
    zone_->setInsertPolicy(QComboBox::NoInsert);
    for (const auto& id : QTimeZone::availableTimeZoneIds()) zone_->addItem(QString::fromLatin1(id));
    const auto local = QTimeZone::systemTimeZoneId();
    zone_->setCurrentText(local.isEmpty() ? QStringLiteral("UTC") : QString::fromLatin1(local));
    fields_->addRow(tr("IANA 时区"), zone_);
    policy_ = new QLabel(this);
    policy_->setObjectName(name("Policy"));
    policy_->setWordWrap(true);
    fields_->addRow(policy_);
    connect(kind_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { showFields(); emit changed(); });
    connect(first_, &QDateTimeEdit::dateTimeChanged, this, &ReminderScheduleEditor::changed);
    connect(interval_, QOverload<int>::of(&QSpinBox::valueChanged), this, &ReminderScheduleEditor::changed);
    connect(clock_, &QTimeEdit::timeChanged, this, &ReminderScheduleEditor::changed);
    connect(cron_, &QLineEdit::textChanged, this, &ReminderScheduleEditor::changed);
    connect(zone_, &QComboBox::currentTextChanged, this, &ReminderScheduleEditor::changed);
    setCalendarAvailable(false);
}

void ReminderScheduleEditor::setCalendarAvailable(bool available)
{
    calendarAvailable_ = available;
    auto* model = static_cast<QStandardItemModel*>(kind_->model());
    for (int i = 1; i < kind_->count(); ++i) model->item(i)->setEnabled(available);
    showFields();
}

void ReminderScheduleEditor::setFixedAvailable(bool available)
{
    fixedAvailable_ = available;
    auto* model = static_cast<QStandardItemModel*>(kind_->model());
    model->item(0)->setEnabled(available);
}

void ReminderScheduleEditor::setSchedule(qint64 firstAtUtcMs, qint64 intervalMs,
                                         const std::optional<loom_ai::ports::ReminderCalendarRule>& calendar)
{
    using loom_ai::ports::ReminderCalendarKind;
    const QSignalBlocker batch(this);
    if (firstAtUtcMs > 0) first_->setDateTime(QDateTime::fromMSecsSinceEpoch(firstAtUtcMs, Qt::LocalTime));
    interval_->setValue(int(qBound<qint64>(0, intervalMs / 60000, std::numeric_limits<int>::max())));
    if (!calendar) {
        kind_->setCurrentIndex(kind_->findData("fixed"));
        return;
    }
    zone_->setCurrentText(calendar->timeZone);
    clock_->setTime(QTime(calendar->hour, calendar->minute));
    cron_->setText(calendar->expression);
    for (int day = 0; day < 7; ++day) weekdays_[day]->setChecked(calendar->weekdays & (1u << day));
    const auto mode = calendar->kind == ReminderCalendarKind::Cron ? "cron" :
                      calendar->kind == ReminderCalendarKind::Weekly ? "weekly" : "daily";
    kind_->setCurrentIndex(kind_->findData(mode));
}

void ReminderScheduleEditor::showRow(QWidget* field, bool visible)
{
    field->setVisible(visible);
    if (auto* label = fields_->labelForField(field)) label->setVisible(visible);
}

void ReminderScheduleEditor::showFields()
{
    const auto mode = kind_->currentData().toString();
    const bool fixed = isFixed();
    const bool workflow = mode_ != Mode::Reminder;
    showRow(kind_, workflow || calendarAvailable_ || !fixed);
    showRow(first_, fixed);
    showRow(interval_, fixed && !workflow);
    showRow(clock_, mode == "daily" || mode == "weekly");
    showRow(days_, mode == "weekly");
    showRow(cron_, mode == "cron");
    showRow(zone_, !fixed);
    if (workflow) {
        policy_->setVisible(!fixed);
        policy_->setText(calendarAvailable_
            ? tr("离线错过多个时刻时，只补最近一次。夏令时跳过不存在的当地时刻，时钟回拨后使用较早的一次。")
            : tr("周期调度服务已停用。"));
        return;
    }
    policy_->setVisible(calendarAvailable_ || !fixed);
    policy_->setText(calendarAvailable_
        ? tr("日历提醒错过多个时刻时，只补最近一次。夏令时跳过不存在的当地时刻，时钟回拨后只提醒较早的一次。")
        : tr("日历服务已停用。可以保留本次输入，或选择一次或固定间隔。"));
}

bool ReminderScheduleEditor::isFixed() const { return kind_->currentData() == "fixed"; }
qint64 ReminderScheduleEditor::firstAtUtcMs() const { return first_->dateTime().toMSecsSinceEpoch(); }
qint64 ReminderScheduleEditor::intervalMs() const { return qint64(interval_->value()) * 60000; }
loom_ai::ports::ReminderCalendarRule ReminderScheduleEditor::rule() const
{
    using loom_ai::ports::ReminderCalendarKind;
    loom_ai::ports::ReminderCalendarRule result{};
    result.timeZone = zone_->currentText().trimmed();
    const auto mode = kind_->currentData().toString();
    if (mode == "cron") {
        result.kind = ReminderCalendarKind::Cron;
        result.expression = cron_->text().simplified();
    } else {
        result.kind = mode == "weekly" ? ReminderCalendarKind::Weekly : ReminderCalendarKind::Daily;
        result.hour = clock_->time().hour();
        result.minute = clock_->time().minute();
        if (result.kind == ReminderCalendarKind::Weekly)
            for (int i = 0; i < 7; ++i)
                if (weekdays_[i]->isChecked()) result.weekdays |= 1u << i;
    }
    return result;
}

QString ReminderScheduleEditor::validationError() const
{
    if (isFixed()) {
        if (!fixedAvailable_) return tr("一次性调度服务已停用");
        return firstAtUtcMs() <= QDateTime::currentMSecsSinceEpoch() ? tr("请选择未来的本地时间") : QString{};
    }
    if (!calendarAvailable_) return tr("日历服务已停用");
    const auto definition = rule();
    if (definition.timeZone.isEmpty()) return tr("请填写 IANA 时区");
    if (definition.kind == loom_ai::ports::ReminderCalendarKind::Weekly && !definition.weekdays) return tr("请至少选择一个重复日");
    if (definition.kind == loom_ai::ports::ReminderCalendarKind::Cron && definition.expression.split(' ', Qt::SkipEmptyParts).size() != 5)
        return tr("Cron 表达式需要五个字段（分、时、日、月、星期）");
    return {};
}
}
