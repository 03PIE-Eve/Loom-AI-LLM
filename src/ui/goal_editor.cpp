#include "goal_editor.hpp"
#include "composer_menu.hpp"
#include "workbench_view.hpp"
#include <loom_ai/conversation_goal.hpp>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace loom::ai::ui {
void WorkbenchView::openGoal()
{
    if (!goalState_.canOpen) return;
    if (goalDialog_) { goalDialog_->raise(); return; }
    auto* dialog = new QDialog(this);
    goalDialog_ = dialog;
    dialog->setObjectName("loomAiGoalDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("会话目标"));
    dialog->resize(480, 320);
    auto* layout = new QVBoxLayout(dialog);
    auto* form = new QFormLayout;
    auto* objective = new QPlainTextEdit(goalState_.objective, dialog);
    objective->setObjectName("loomAiGoalObjective");
    objective->setPlaceholderText(tr("描述目标及判断任务完成的条件"));
    objective->setReadOnly(!goalState_.maySave);
    form->addRow(tr("目标"), objective);
    auto* rounds = new QSpinBox(dialog);
    rounds->setObjectName("loomAiGoalBudget");
    rounds->setRange(1, loom_ai::ports::maxGoalRounds);
    rounds->setValue(goalState_.roundLimit);
    rounds->setReadOnly(!goalState_.maySave);
    form->addRow(tr("最多工作轮数"), rounds);
    layout->addLayout(form);

    auto* destination = new QLabel(dialog);
    destination->setTextFormat(Qt::PlainText);
    destination->setWordWrap(true);
    QString info = goalState_.status;
    if (goalState_.maySave || goalState_.mayResume) {
        if (!info.isEmpty()) info += QLatin1Char('\n');
        info += tr("%1\n%2\n发送目标和此版本由同一模型与端点生成的报告。启动后会在会话中继续执行，直到暂停、完成、受阻或用完轮数。")
                    .arg(goalState_.model, goalState_.endpoint);
        if (goalState_.modelControl) {
            info += QLatin1Char('\n');
            info += tr("执行期间，模型可以读取当前会话目标并提议暂停。提议获准后，会先保存本轮报告，再暂停执行。");
        }
    }
    destination->setText(info);
    layout->addWidget(destination);

    const auto searchScope = goalWorkspaceSearchScope();
    auto* search = new QCheckBox(dialog);
    search->setObjectName("loomAiGoalWorkspaceSearch");
    search->setVisible(!goalState_.workspaceSearchGeneration.isEmpty() && (goalState_.maySave || goalState_.mayResume) &&
                       searchScope.workspaceId == goalState_.workspaceId && !searchScope.root.identity.isEmpty());
    const auto directory = searchScope.relativeDirectory.isEmpty() ? tr("工作区根目录") : searchScope.relativeDirectory;
    search->setText(tr("允许申请检索 %1").arg(directory));
    layout->addWidget(search);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* save = buttons->addButton(tr("保存并开始"), QDialogButtonBox::ActionRole);
    auto* resume = buttons->addButton(tr("恢复执行"), QDialogButtonBox::ActionRole);
    auto* pause = buttons->addButton(tr("暂停执行"), QDialogButtonBox::ActionRole);
    auto* clear = buttons->addButton(tr("清除目标"), QDialogButtonBox::DestructiveRole);
    save->setObjectName("loomAiGoalStart");
    resume->setObjectName("loomAiGoalResume");
    pause->setObjectName("loomAiGoalPause");
    clear->setObjectName("loomAiGoalClear");
    save->setVisible(goalState_.maySave);
    resume->setVisible(goalState_.mayResume);
    pause->setVisible(goalState_.mayPause);
    clear->setVisible(goalState_.mayClear);
    auto validate = [objective, save, resume, rounds, state = goalState_] {
        const auto text = objective->toPlainText().trimmed();
        const bool modified = text != state.objective || rounds->value() != state.roundLimit;
        save->setEnabled(state.maySave && modified && !text.isEmpty() && text.size() <= 8192);
        resume->setEnabled(state.mayResume && !modified);
    };
    connect(objective, &QPlainTextEdit::textChanged, dialog, validate);
    connect(rounds, qOverload<int>(&QSpinBox::valueChanged), dialog, validate);
    validate();
    auto send = [this, dialog, objective, rounds, search, searchScope, id = activeId_, state = goalState_, settings = modelSettings_](GoalAction action) {
        const auto text = objective->toPlainText().trimmed();
        const auto limit = rounds->value();
        const bool optedIn = search->isVisible() && search->isChecked() &&
            (action == GoalAction::SaveAndRun || action == GoalAction::Resume);
        emit goalRequested(id, state.goalId, state.revision, action, text, limit, settings, state.modelControl,
                           state.workspaceId, optedIn ? std::optional{searchScope} : std::nullopt, state.workspaceSearchGeneration);
        dialog->accept();
    };
    connect(save, &QPushButton::clicked, dialog, [send] { send(GoalAction::SaveAndRun); });
    connect(resume, &QPushButton::clicked, dialog, [send] { send(GoalAction::Resume); });
    connect(pause, &QPushButton::clicked, dialog, [send] { send(GoalAction::Pause); });
    connect(clear, &QPushButton::clicked, dialog, [send] { send(GoalAction::Clear); });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog->open();
}

void WorkbenchView::setGoalState(GoalPanelState state)
{
    goalState_ = std::move(state);
    goalButton_->setVisible(goalState_.visible);
    goalButton_->setEnabled(goalState_.canOpen);
    goalButton_->setText(goalState_.goalId.isEmpty() ? tr("目标") :
          tr("目标 · %1/%2").arg(goalState_.admittedRounds).arg(goalState_.roundLimit));
    goalButton_->setToolTip(goalState_.status);
    goalButton_->setAccessibleDescription(goalState_.status);
    composerMenu_->refreshIfOpen();
}
}
