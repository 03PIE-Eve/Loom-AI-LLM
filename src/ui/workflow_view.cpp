#include "workbench_view.hpp"
#include "composer_menu.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::ai::ui {
namespace {
namespace ports = loom_ai::ports;
using ports::WorkflowStatus;

bool sameDefinition(const ports::WorkflowTemplateDefinition& left, const ports::WorkflowTemplateDefinition& right)
{
    return left.id == right.id && left.label == right.label &&
        std::equal(left.fields.cbegin(), left.fields.cend(), right.fields.cbegin(), right.fields.cend(),
                   [](const auto& a, const auto& b) { return a.id == b.id && a.label == b.label; });
}

QString statusText(WorkflowStatus status)
{
    switch (status) {
    case WorkflowStatus::Pending: return WorkbenchView::tr("等待开始");
    case WorkflowStatus::Running: return WorkbenchView::tr("运行中");
    case WorkflowStatus::Completed: return WorkbenchView::tr("已完成");
    case WorkflowStatus::Failed: return WorkbenchView::tr("失败");
    case WorkflowStatus::Cancelled: return WorkbenchView::tr("已取消");
    case WorkflowStatus::Interrupted: return WorkbenchView::tr("已中断");
    }
    return {};
}

bool expandedByDefault(WorkflowStatus status)
{
    return status != WorkflowStatus::Pending && status != WorkflowStatus::Completed;
}

QString disclosureKey(const ports::WorkflowRunIdentity& identity)
{
    const auto& owner = identity.owner;
    return owner.historyId + QChar::Null + owner.conversationId + QChar::Null + owner.workspaceId + QChar::Null +
        owner.runId + QChar::Null + identity.templateId;
}

QLabel* workflowLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    return label;
}

void addStatusRow(QVBoxLayout& layout, const QString& title, WorkflowStatus status, const QString& objectName,
                  const QString& id, QWidget* details = nullptr, bool open = false,
                  std::function<void(bool)> remember = {})
{
    auto* row = new QWidget(layout.parentWidget());
    row->setObjectName(objectName);
    row->setProperty("workflowNodeId", id);
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(6);
    if (details) {
        auto* toggle = new QToolButton(row);
        toggle->setObjectName(objectName + QStringLiteral("Toggle"));
        toggle->setAccessibleName(title);
        toggle->setText(QString(title).replace(QLatin1Char('&'), QStringLiteral("&&")));
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setAutoRaise(true);
        toggle->setCheckable(true);
        toggle->setChecked(open);
        toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        details->setVisible(open);
        QObject::connect(toggle, &QToolButton::toggled, details, [details, toggle, remember = std::move(remember)](bool shown) {
            toggle->setArrowType(shown ? Qt::DownArrow : Qt::RightArrow);
            details->setVisible(shown);
            remember(shown);
        });
        line->addWidget(toggle, 0, Qt::AlignLeft);
    } else {
        auto* name = workflowLabel(title, row);
        name->setWordWrap(true);
        line->addWidget(name);
    }
    line->addStretch(1);
    auto* state = workflowLabel(QStringLiteral("●  %1").arg(statusText(status)), row);
    state->setObjectName(QStringLiteral("loomAiWorkflowStatus"));
    state->setAccessibleName(statusText(status));
    line->addWidget(state);
    layout.addWidget(row);
    if (details) layout.addWidget(details);
}

} // namespace

bool WorkflowRunView::operator==(const WorkflowRunView& other) const
{
    const auto& a = snapshot;
    const auto& b = other.snapshot;
    return canResume == other.canResume && canCancel == other.canCancel &&
        ports::sameWorkflowIdentity(a.identity, b.identity) && a.status == b.status && a.report == b.report &&
        std::equal(a.stages.cbegin(), a.stages.cend(), b.stages.cbegin(), b.stages.cend(), [](const auto& left, const auto& right) {
            return left.id == right.id && left.label == right.label && left.status == right.status &&
                std::equal(left.members.cbegin(), left.members.cend(), right.members.cbegin(), right.members.cend(),
                    [](const auto& x, const auto& y) { return x.id == y.id && x.label == y.label && x.status == y.status; });
        });
}

void WorkbenchView::setWorkflowTemplates(const QVector<ports::WorkflowTemplateDefinition>& templates)
{
    if (std::equal(workflowTemplates_.cbegin(), workflowTemplates_.cend(), templates.cbegin(), templates.cend(), sameDefinition))
        return;
    closeWorkflowForm();
    workflowTemplates_ = templates;
    updateWorkflowControls();
    composerMenu_->refreshIfOpen();
}

bool WorkbenchView::hasWorkflowTemplate(const QString& id) const
{
    return std::any_of(workflowTemplates_.cbegin(), workflowTemplates_.cend(), [&](const auto& item) { return item.id == id; });
}

bool WorkbenchView::canLaunchWorkflow() const
{
    return !workflowTemplates_.isEmpty() && !historyRequired_ && !historyLoading_ && !running_ &&
        !archivedSessions_->isChecked() && !submissions_.contains(activeId_) && approval_.id.isEmpty() &&
        !questionCard_->ownsComposer() && !delegatedReviewPage_ && historyImageScope_ &&
        !historyImageScope_->archived && historyImageScope_->conversation == activeId_ && transcriptSession_ == activeId_;
}

void WorkbenchView::openWorkflowTemplates()
{
    if (!canLaunchWorkflow()) return;
    if (workflowForm_) {
        workflowForm_->raise();
        workflowForm_->activateWindow();
        return;
    }
    if (workflowTemplates_.size() == 1) {
        openWorkflowForm(workflowTemplates_.constFirst());
        return;
    }
    if (workflowMenu_) return;
    auto* menu = new QMenu(workflowLauncher_);
    workflowMenu_ = menu;
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    for (const auto& item : workflowTemplates_) {
        auto* action = menu->addAction(item.label);
        connect(action, &QAction::triggered, menu, [this, item] { openWorkflowForm(item); });
    }
    menu->popup(workflowLauncher_->mapToGlobal(workflowLauncher_->rect().bottomLeft()));
}

void WorkbenchView::openWorkflowForm(const ports::WorkflowTemplateDefinition& definition)
{
    if (!canLaunchWorkflow() || workflowForm_ || definition.fields.isEmpty() || !hasWorkflowTemplate(definition.id)) return;
    const auto scope = *historyImageScope_;
    const auto draftKey = scope.conversation + QChar::Null + scope.workspace + QChar::Null + definition.id;
    const auto previous = workflowFormDrafts_.value(draftKey);
    auto* dialog = new QDialog(this);
    workflowForm_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiWorkflowForm"));
    dialog->setWindowTitle(definition.label);
    dialog->resize(520, 415);
    auto* layout = new QVBoxLayout(dialog);
    if (!modelSettings_.model.isEmpty()) {
        auto* model = workflowLabel(tr("运行模型 · %1").arg(modelSettings_.model), dialog);
        model->setWordWrap(true);
        layout->addWidget(model);
    }
    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft);
    form->setRowWrapPolicy(QFormLayout::WrapAllRows);
    layout->addLayout(form, 1);
    QVector<QPlainTextEdit*> editors;
    for (const auto& field : definition.fields) {
        auto* editor = new QPlainTextEdit(dialog);
        editor->setObjectName(QStringLiteral("loomAiWorkflowInput_") + field.id);
        editor->setAccessibleName(field.label);
        editor->setMinimumHeight(72);
        editor->setTabChangesFocus(true);
        const auto saved = std::find_if(previous.cbegin(), previous.cend(), [&](const auto& value) { return value.id == field.id; });
        if (saved != previous.cend()) editor->setPlainText(saved->text);
        auto* label = workflowLabel(field.label, dialog);
        label->setBuddy(editor);
        form->addRow(label, editor);
        editors.append(editor);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* run = buttons->addButton(tr("运行工作流"), QDialogButtonBox::AcceptRole);
    run->setObjectName(QStringLiteral("loomAiWorkflowStart"));
    auto* schedule = buttons->addButton(tr("预约…"), QDialogButtonBox::ActionRole);
    schedule->setObjectName(QStringLiteral("loomAiWorkflowScheduleOpen"));
    workflowScheduleAction_ = schedule;
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    const auto input = [editors, definition] {
        QVector<ports::WorkflowTextField> values;
        for (int i = 0; i < editors.size(); ++i) values.append({definition.fields.at(i).id, editors.at(i)->toPlainText()});
        return values;
    };
    const auto checkFields = [this, run, schedule, input, draftKey] {
        const auto fields = input();
        if (std::any_of(fields.cbegin(), fields.cend(), [](const auto& field) { return !field.text.isEmpty(); }))
            workflowFormDrafts_.insert(draftKey, fields);
        else workflowFormDrafts_.remove(draftKey);
        const bool ready = std::all_of(fields.cbegin(), fields.cend(), [](const auto& field) {
            return field.text.isValidUtf16() && !field.text.trimmed().isEmpty();
        });
        run->setEnabled(ready);
        schedule->setProperty("fieldsReady", ready);
        updateWorkflowScheduleControls();
    };
    for (auto* editor : editors) connect(editor, &QPlainTextEdit::textChanged, dialog, [this, checkFields] {
        closeWorkflowScheduleEditor();
        checkFields();
    });
    checkFields();
    const auto current = [this, dialog, scope, definition] {
        return workflowForm_ == dialog && dialog->isVisible() && canLaunchWorkflow() &&
            scope.conversation == historyImageScope_->conversation && scope.workspace == historyImageScope_->workspace &&
            hasWorkflowTemplate(definition.id);
    };
    connect(run, &QPushButton::clicked, dialog, [this, dialog, run, definition, input, draftKey, current] {
        if (!run->isEnabled() || !current()) return;
        const auto accepted = input();
        workflowFormDrafts_.remove(draftKey);
        workflowForm_.clear();
        dialog->accept();
        Q_EMIT workflowRequested(definition.id, accepted);
    });
    connect(schedule, &QPushButton::clicked, dialog, [this, schedule, definition, input, current] {
        if (schedule->isVisible() && schedule->isEnabled() && current() && canScheduleTemplate())
            openWorkflowScheduleEditor(definition, input());
    });
    dialog->show();
    editors.constFirst()->setFocus();
}

void WorkbenchView::closeWorkflowForm()
{
    closeWorkflowScheduleEditor();
    workflowScheduleAction_.clear();
    if (auto* menu = workflowMenu_.data()) {
        workflowMenu_.clear();
        menu->close();
    }
    if (auto* form = workflowForm_.data()) {
        workflowForm_.clear();
        form->reject();
    }
}

bool WorkbenchView::workflowActionCurrent(const ports::WorkflowRunIdentity& identity, bool resume) const
{
    if (historyRequired_ || historyLoading_ || !historyImageScope_ || historyImageScope_->archived ||
        archivedSessions_->isChecked() || activeId_ != transcriptSession_ ||
        historyImageScope_->conversation != activeId_ || identity.owner.conversationId != activeId_ ||
        identity.owner.workspaceId != historyImageScope_->workspace || delegatedReviewPage_ ||
        (resume && (!canLaunchWorkflow() || !hasWorkflowTemplate(identity.templateId)))) return false;
    return std::any_of(messages_.cbegin(), messages_.cend(), [&](const Message& message) {
        return message.workflow && message.runId == identity.owner.runId &&
            ports::sameWorkflowIdentity(message.workflow->snapshot.identity, identity) &&
            (resume ? message.workflow->canResume : message.workflow->canCancel);
    });
}

void WorkbenchView::updateWorkflowControls()
{
    if (!workflowLauncher_) return;
    const bool ready = canLaunchWorkflow();
    workflowLauncher_->setVisible(!workflowTemplates_.isEmpty());
    workflowLauncher_->setEnabled(ready);
    if (!ready) closeWorkflowForm();
    updateWorkflowScheduleControls();
    for (const auto& item : workflowControls_) {
        if (item.button) item.button->setEnabled(workflowActionCurrent(item.identity, item.resume));
    }
}

void WorkbenchView::addWorkflowRun(QVBoxLayout& layout, const Message& message)
{
    const auto& view = *message.workflow;
    const auto& run = view.snapshot;
    const auto key = disclosureKey(run.identity);
    const auto open = [this](const QString& id, WorkflowStatus status) {
        auto item = workflowDisclosures_.find(id);
        if (item == workflowDisclosures_.end() || item->status != status)
            item = workflowDisclosures_.insert(id, {status, expandedByDefault(status)});
        return item->open;
    };
    const auto save = [this](const QString& id) {
        return [this, id](bool expanded) {
            const auto item = workflowDisclosures_.find(id);
            if (item != workflowDisclosures_.end()) item->open = expanded;
        };
    };
    auto* stages = new QWidget(layout.parentWidget());
    auto* stageLayout = new QVBoxLayout(stages);
    stageLayout->setContentsMargins(16, 0, 0, 0);
    stageLayout->setSpacing(4);
    for (const auto& stage : run.stages) {
        QWidget* members = nullptr;
        if (!stage.members.isEmpty()) {
            members = new QWidget(stages);
            auto* memberLayout = new QVBoxLayout(members);
            memberLayout->setContentsMargins(18, 0, 0, 0);
            memberLayout->setSpacing(3);
            for (const auto& member : stage.members)
                addStatusRow(*memberLayout, member.label, member.status, QStringLiteral("loomAiWorkflowMember"), member.id);
        }
        const auto stageKey = key + QChar::Null + stage.id;
        addStatusRow(*stageLayout, stage.label, stage.status, QStringLiteral("loomAiWorkflowStage"), stage.id,
                     members, open(stageKey, stage.status), save(stageKey));
    }
    const auto title = message.text.isEmpty() ? tr("工作流") : message.text;
    addStatusRow(layout, title, run.status, QStringLiteral("loomAiWorkflowRun"), run.identity.owner.runId,
                 stages, open(key, run.status), save(key));
    if (!view.canResume && !view.canCancel) return;
    auto* controls = new QHBoxLayout;
    const auto addControl = [&, identity = run.identity](bool resume) {
        auto* button = new QPushButton(resume ? tr("继续工作流") : tr("取消工作流"), layout.parentWidget());
        button->setObjectName(resume ? QStringLiteral("loomAiWorkflowResume") : QStringLiteral("loomAiWorkflowCancel"));
        button->setEnabled(workflowActionCurrent(identity, resume));
        connect(button, &QPushButton::clicked, this, [this, identity, resume, button = QPointer<QPushButton>(button)] {
            if (!button || !button->isEnabled() || !button->isVisible() || !workflowActionCurrent(identity, resume)) return;
            if (resume) Q_EMIT workflowResumeRequested(identity);
            else Q_EMIT workflowCancelRequested(identity);
        });
        controls->addWidget(button);
        workflowControls_.append({button, identity, resume});
    };
    if (view.canResume) addControl(true);
    if (view.canCancel) addControl(false);
    controls->addStretch(1);
    layout.addLayout(controls);
}

} // namespace loom::ai::ui
