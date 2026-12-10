#include "workbench_view.hpp"
#include "transcript_navigation.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

namespace loom::ai::ui {

void WorkbenchView::buildWorkspaceSelector(QVBoxLayout& layout, QWidget* sidebar)
{
    auto* row = new QHBoxLayout;
    workspaceSelector_ = new QComboBox(sidebar);
    workspaceSelector_->setObjectName("loomAiWorkspace");
    workspaceSelector_->setAccessibleName(tr("选择工作区"));
    workspaceSelector_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    workspaceActions_ = new QPushButton(tr("管理"), sidebar);
    workspaceActions_->setObjectName("loomAiWorkspaceActions");
    workspaceActions_->setAccessibleName(tr("管理工作区"));
    row->addWidget(workspaceSelector_, 1);
    row->addWidget(workspaceActions_);
    layout.addLayout(row);
    setWorkspaces({}, {}, true);
    connect(workspaceSelector_, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        closeHistorySearch();
        emit workspaceRequested(workspaceSelector_->itemData(index).toString(), index == 0);
    });
    connect(workspaceActions_, &QPushButton::clicked, this, &WorkbenchView::showWorkspaceActions);
    browseFiles_ = new QPushButton(tr("浏览工作区文件"), sidebar);
    browseFiles_->setObjectName("loomAiBrowseFiles");
    browseFiles_->hide();
    layout.addWidget(browseFiles_);
    connect(browseFiles_, &QPushButton::clicked, this, &WorkbenchView::showFiles);
    historySearch_ = new QPushButton(tr("搜索会话内容"), sidebar);
    historySearch_->setObjectName("loomAiHistorySearch");
    layout.addWidget(historySearch_);
    connect(historySearch_, &QPushButton::clicked, this, &WorkbenchView::openHistorySearch);
}

void WorkbenchView::setCatalogFilter(const QString& title, bool archived)
{
    if (archivedSessions_->isChecked() != archived) {
        closeHistorySearch();
        closeDelegatedReview();
    }
    const QSignalBlocker a(archivedSessions_), b(sessionSearch_);
    archivedSessions_->setChecked(archived);
    sessionSearch_->setText(title);
}

void WorkbenchView::setWorkspaces(const QVector<WorkspaceSummary>& groups, const QString& id, bool all)
{
    if (selectedWorkspace_ != id || allWorkspaces_ != all) {
        closeHistorySearch();
        closeDelegatedReview();
    }
    allWorkspaces_ = all;
    selectedWorkspace_ = id;
    workspaces_ = groups;
    const QSignalBlocker block(workspaceSelector_);
    if (!workspaceSelector_->count()) {
        workspaceSelector_->addItem(tr("全部工作区"));
        workspaceSelector_->addItem(tr("未分组"), QString{});
    }
    while (workspaceSelector_->count() > groups.size() + 2)
        workspaceSelector_->removeItem(workspaceSelector_->count() - 1);
    int selected = all ? 0 : (id.isEmpty() ? 1 : -1);
    for (int i = 0; i < groups.size(); ++i) {
        const auto& group = groups[i];
        const int index = i + 2;
        if (index == workspaceSelector_->count()) workspaceSelector_->addItem(group.title, group.id);
        else {
            workspaceSelector_->setItemText(index, group.title);
            workspaceSelector_->setItemData(index, group.id);
        }
        if (id == group.id) selected = index;
    }
    workspaceSelector_->setCurrentIndex(selected);
}

void WorkbenchView::showWorkspaceActions()
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const auto id = selectedWorkspace_;
    const auto name = workspaceSelector_->currentText();
    auto edit = [this](QString id, QString title) {
        auto* dialog = new QInputDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setObjectName("loomAiWorkspaceName");
        dialog->setWindowTitle(id.isEmpty() ? tr("新建工作区") : tr("重命名工作区"));
        dialog->setLabelText(tr("工作区名称"));
        dialog->setTextValue(title);
        connect(dialog, &QInputDialog::textValueSelected, this, [this, id](const QString& text) {
            if (text.trimmed().isEmpty()) return;
            if (id.isEmpty()) emit createWorkspaceRequested(text.trimmed());
            else emit renameWorkspaceRequested(id, text.trimmed());
        });
        dialog->open();
    };
    menu->addAction(tr("新建工作区…"), this, [edit] { edit({}, {}); })->setObjectName("loomAiCreateWorkspace");
    if (!id.isEmpty()) {
        menu->addAction(tr("重命名工作区…"), this, [edit, id, name] { edit(id, name); });
        menu->addAction(tr("移除工作区…"), this, [this, id, name] {
            auto* dialog = new QDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowTitle(tr("移除工作区"));
            auto* box = new QVBoxLayout(dialog);
            auto* label = new QLabel(dialog);
            label->setTextFormat(Qt::PlainText);
            label->setText(tr("移除“%1”？其中的会话将移入“未分组”。").arg(name));
            box->addWidget(label);
            auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
            actions->addButton(tr("移除"), QDialogButtonBox::AcceptRole);
            box->addWidget(actions);
            connect(actions, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
            connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
            connect(dialog, &QDialog::accepted, this, [this, id] { emit removeWorkspaceRequested(id); });
            dialog->open();
        });
    }
    menu->popup(workspaceActions_->mapToGlobal(QPoint(0, workspaceActions_->height())));
}

void WorkbenchView::appendWorkspaceMoves(QMenu& menu, const QString& session, const QString& from)
{
    if (workspaces_.isEmpty()) return;
    auto* move = menu.addMenu(tr("移到工作区"));
    auto add = [&](const QString& id, const QString& name) {
        auto* action = move->addAction(name, this, [this, session, id] { emit moveSessionRequested(session, id); });
        action->setEnabled(id != from);
    };
    add({}, tr("未分组"));
    for (const auto& group : workspaces_) add(group.id, group.title);
}

void WorkbenchView::closeHistorySearch()
{
    if (historySearchDialog_) historySearchDialog_->reject();
}

void WorkbenchView::openHistorySearch()
{
    if (historySearchDialog_) { historySearchDialog_->raise(); return; }
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("loomAiHistorySearchDialog");
    dialog->setWindowTitle(tr("搜索会话内容"));
    dialog->resize(550, 420);
    historySearchDialog_ = dialog;
    auto* layout = new QVBoxLayout(dialog);
    auto* query = new QLineEdit(dialog);
    query->setObjectName("loomAiHistoryQuery");
    query->setPlaceholderText(tr("搜索%1中的提问和已完成回答").arg(workspaceSelector_->currentText()));
    query->setClearButtonEnabled(true);
    layout->addWidget(query);
    auto* list = new QListWidget(dialog);
    list->setObjectName("loomAiHistoryHits");
    list->setWordWrap(true);
    layout->addWidget(list);
    auto* status = new QLabel(dialog);
    status->setTextFormat(Qt::PlainText);
    status->setObjectName("loomAiHistorySearchStatus");
    layout->addWidget(status);
    auto* timer = new QTimer(dialog);
    timer->setSingleShot(true);
    timer->setInterval(180);
    connect(query, &QLineEdit::textChanged, dialog, [this, timer, list, status](const QString& text) {
        searchRequest_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        list->clear();
        timer->stop();
        status->clear();
        if (!text.simplified().isEmpty()) { status->setText(tr("正在搜索…")); timer->start(); }
    });
    connect(timer, &QTimer::timeout, dialog, [this, query] { emit historySearchRequested(searchRequest_, query->text()); });
    auto activate = [this, dialog](QListWidgetItem* item) {
        if (historySearchDialog_ != dialog) return;
        emit historyHitRequested(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString(),
                                 item->data(Qt::UserRole + 2).toBool());
        dialog->accept();
    };
    connect(list, &QListWidget::itemClicked, dialog, activate);
    connect(list, &QListWidget::itemActivated, dialog, activate);
    connect(dialog, &QDialog::finished, this, [this, dialog, timer] {
        timer->stop();
        if (historySearchDialog_ != dialog) return;
        historySearchDialog_.clear();
        searchRequest_.clear();
        emit historySearchRequested({}, {});
    });
    dialog->open();
    query->setFocus();
}

void WorkbenchView::setHistorySearchResults(const QString& request, const QVector<HistorySearchHit>& hits, const QString& error)
{
    if (!historySearchDialog_ || request.isEmpty() || searchRequest_ != request) return;
    auto* list = historySearchDialog_->findChild<QListWidget*>("loomAiHistoryHits");
    list->clear();
    for (const auto& hit : hits) {
        const auto role = hit.answer ? tr("回答") : tr("提问");
        auto* item = new QListWidgetItem(tr("%1 · %2\n%3").arg(hit.title, role, hit.snippet), list);
        item->setData(Qt::UserRole, hit.sessionId);
        item->setData(Qt::UserRole + 1, hit.runId);
        item->setData(Qt::UserRole + 2, hit.answer);
    }
    auto* status = historySearchDialog_->findChild<QLabel*>("loomAiHistorySearchStatus");
    status->setText(error.isEmpty() ? (hits.isEmpty() ? tr("没有匹配的消息") : tr("显示 %1 条结果").arg(hits.size())) : error);
    if (!hits.isEmpty()) list->setCurrentRow(0);
}

void WorkbenchView::revealHistoryHit(const QString& session, const QString& run, bool answer)
{
    if (activeId_ != session || transcriptSession_ != session) return;
    auto* find = findChild<QPushButton*>("loomAiFindToggle");
    find->setChecked(true);
    navigation_->reveal(answer ? run : QStringLiteral("question-") + run);
}
}
