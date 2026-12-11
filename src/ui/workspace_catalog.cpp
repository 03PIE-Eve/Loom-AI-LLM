#include "workbench_view.hpp"
#include "session_catalog_projection.hpp"
#include "transcript_navigation.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

namespace loom::ai::ui {
namespace {

constexpr int workspaceHeaderRole = Qt::UserRole + 5;
const auto sessionOrderMime = QStringLiteral("application/x-loom-session-order");

QString sessionId(const QTreeWidgetItem* item)
{
    return item ? item->data(0, Qt::UserRole).toString() : QString{};
}

bool canReorder(const QTreeWidgetItem* source, const QTreeWidgetItem* target)
{
    return !sessionId(source).isEmpty() && !sessionId(target).isEmpty() && source != target &&
        source->parent() == target->parent() && source->data(0, Qt::UserRole + 2).toBool() == target->data(0, Qt::UserRole + 2).toBool();
}

QTreeWidgetItem* adjacentSession(QTreeWidget* tree, QTreeWidgetItem* source, bool before)
{
    if (!source) return nullptr;
    auto* parent = source->parent() ? source->parent() : tree->invisibleRootItem();
    auto* neighbor = parent->child(parent->indexOfChild(source) + (before ? -1 : 1));
    return canReorder(source, neighbor) ? neighbor : nullptr;
}

class SessionCatalogTree final : public QTreeWidget {
public:
    using Reorder = std::function<void(const QString&, const QString&, bool)>;

    SessionCatalogTree(QWidget* parent, Reorder reorder) : QTreeWidget(parent), reorder_(std::move(reorder))
    {
        setDragDropMode(QAbstractItemView::InternalMove);
        setDragDropOverwriteMode(false);
        setDropIndicatorShown(false);
    }

protected:
    QStringList mimeTypes() const override { return {sessionOrderMime}; }

    void startDrag(Qt::DropActions) override
    {
        auto* source = currentItem();
        if (sessionId(source).isEmpty() || !source->isSelected()) return;
        dragged_ = indexFromItem(source);
        auto* data = new QMimeData;
        // The originating tree owns the row identity. The MIME payload never carries session data.
        data->setData(sessionOrderMime, {});
        auto* drag = new QDrag(this);
        drag->setMimeData(data);
        const QPointer<SessionCatalogTree> alive(this);
        // The controller commits the move. Qt's default item-view drag would remove the source row.
        drag->exec(Qt::MoveAction);
        if (!alive) return;
        dragged_ = QPersistentModelIndex{};
        finishDrag();
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (ownsDrag(event)) QTreeWidget::dragEnterEvent(event);
        else event->ignore();
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (!ownsDrag(event)) {
            finishDrag();
            event->ignore();
            return;
        }
        const bool valid = dropTarget(event->pos());
        setDropIndicatorShown(valid);
        QTreeWidget::dragMoveEvent(event);
        if (!valid) event->ignore();
        viewport()->update();
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override
    {
        setDropIndicatorShown(false);
        QTreeWidget::dragLeaveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        const auto* target = ownsDrag(event) ? dropTarget(event->pos()) : nullptr;
        finishDrag();
        if (!target) { event->ignore(); return; }

        const auto source = sessionId(itemFromIndex(dragged_));
        const auto destination = sessionId(target);
        const bool before = event->pos().y() < visualItemRect(target).center().y();
        event->setDropAction(Qt::MoveAction);
        event->accept();
        reorder_(source, destination, before);
    }

private:
    bool ownsDrag(const QDropEvent* event) const
    {
        return dragEnabled() && dragged_.isValid() && event->source() == this &&
            event->possibleActions().testFlag(Qt::MoveAction) && event->mimeData()->hasFormat(sessionOrderMime);
    }

    const QTreeWidgetItem* dropTarget(const QPoint& pos) const
    {
        const auto* target = itemAt(pos);
        return canReorder(itemFromIndex(dragged_), target) && visualItemRect(target).contains(pos) ? target : nullptr;
    }

    void finishDrag()
    {
        stopAutoScroll();
        setState(NoState);
        setDropIndicatorShown(false);
        viewport()->update();
    }

    Reorder reorder_;
    QPersistentModelIndex dragged_;
};

bool isDeliverable(const Message& message)
{
    return message.kind == Message::Kind::Assistant && message.deliverable != DeliverableKind::None &&
           !message.runId.isEmpty() && !message.text.trimmed().isEmpty();
}

}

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
        const auto id = workspaceSelector_->itemData(index).toString();
        const bool all = index == 0;
        closeHistorySearch();
        closeHistoryImage();
        if (selectedWorkspace_ != id || allWorkspaces_ != all) {
            closeReportPreview();
            closeWorkflowScheduleEditor();
            closeWorkflowSchedules();
            dismissWorkspaceReadArtifact();
            revokeHistoryAttachmentApproval(activeId_);
            updateControls();
        }
        emit workspaceRequested(id, all);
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

void WorkbenchView::buildSessionCatalog(QVBoxLayout& layout, QWidget* sidebar)
{
    sessionCatalogMode_ = new QComboBox(sidebar);
    sessionCatalogMode_->setObjectName(QStringLiteral("loomAiSessionCatalogMode"));
    sessionCatalogMode_->setAccessibleName(tr("会话视图"));
    sessionCatalogMode_->setToolTip(tr("切换会话的显示方式"));
    sessionCatalogMode_->addItem(tr("平铺"), QStringLiteral("flat"));
    sessionCatalogMode_->addItem(tr("按工作区"), QStringLiteral("workspace"));
    sessionCatalogMode_->addItem(tr("按工作区树"), QStringLiteral("tree"));
    sessionOrderMode_ = new QComboBox(sidebar);
    sessionOrderMode_->setObjectName(QStringLiteral("loomAiSessionOrderMode"));
    sessionOrderMode_->setAccessibleName(tr("会话排序"));
    sessionOrderMode_->setToolTip(tr("切回最近提问会重置手动顺序"));
    sessionOrderMode_->addItem(tr("最近提问"), QStringLiteral("recent"));
    sessionOrderMode_->addItem(tr("手动排序"), QStringLiteral("manual"));
    auto* controls = new QHBoxLayout;
    controls->addWidget(sessionCatalogMode_, 1);
    controls->addWidget(sessionOrderMode_, 1);
    layout.addLayout(controls);
    connect(sessionOrderMode_, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        const auto mode = sessionOrderMode_->itemData(index).toString();
        {
            const QSignalBlocker block(sessionOrderMode_);
            sessionOrderMode_->setCurrentIndex(confirmedSessionOrderIndex_);
        }
        if (!mode.isEmpty() && !historyRequired_ && !historyLoading_) emit sessionOrderModeRequested(mode);
    });

    sessions_ = new SessionCatalogTree(sidebar, [this](const QString& source, const QString& target, bool before) {
        requestSessionReorder(source, target, before);
    });
    sessions_->setObjectName(QStringLiteral("loomAiSessions"));
    sessions_->setAccessibleName(tr("会话历史"));
    sessions_->setHeaderHidden(true);
    sessions_->header()->setSectionResizeMode(QHeaderView::Stretch);
    sessions_->setRootIsDecorated(false);
    sessions_->setIndentation(14);
    sessions_->setUniformRowHeights(true);
    sessions_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sessions_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout.addWidget(sessions_, 1);
    connect(sessions_, &QWidget::customContextMenuRequested, this, &WorkbenchView::sessionMenu);
    connect(sessions_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        if (!item) return;
        const auto id = item->data(0, Qt::UserRole).toString();
        if (!id.isEmpty()) emit sessionRequested(id);
    });
    for (const bool before : {true, false}) {
        auto* shortcut = new QShortcut(QKeySequence(before ? Qt::ALT | Qt::Key_Up : Qt::ALT | Qt::Key_Down), sessions_);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, before] {
            auto* source = sessions_->currentItem();
            requestSessionReorder(sessionId(source), sessionId(adjacentSession(sessions_, source, before)), before);
        });
    }
    for (const auto key : {QKeySequence(Qt::Key_Menu), QKeySequence(Qt::SHIFT | Qt::Key_F10)}) {
        auto* shortcut = new QShortcut(key, sessions_);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this] {
            auto* current = sessions_->currentItem();
            if (!current) return;
            sessions_->scrollToItem(current);
            const auto rect = sessions_->visualItemRect(current);
            if (rect.isValid()) sessionMenu(rect.center());
        });
    }
    connect(sessions_, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) {
        const auto workspace = item->data(0, workspaceHeaderRole);
        if (!workspace.isValid()) return;
        collapsedWorkspaceIds_.insert(workspace.toString());
        notifySessionCatalogLayout();
    });
    connect(sessions_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        const auto workspace = item->data(0, workspaceHeaderRole);
        if (!workspace.isValid()) return;
        selectCatalogSession(item);
        if (collapsedWorkspaceIds_.remove(workspace.toString())) notifySessionCatalogLayout();
    });
    connect(sessionCatalogMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        rebuildSessionCatalog();
        notifySessionCatalogLayout();
    });
    connect(sessionSearch_, &QLineEdit::returnPressed, this, [this] {
        if (historyRequired_ || historyLoading_) return;
        const auto title = sessionSearch_->text().trimmed();
        const auto hit = std::find_if(catalogSessions_.cbegin(), catalogSessions_.cend(), [&](const SessionSummary& session) {
            return session.archived == archivedSessions_->isChecked() && sessionItems_.contains(session.id) &&
                sessionItems_.value(session.id)->data(0, Qt::UserRole + 1).toString().contains(title, Qt::CaseInsensitive);
        });
        if (hit == catalogSessions_.cend()) return;
        const auto id = hit->id;
        revealCatalogSession(id);
        emit sessionRequested(id);
    });
}

void WorkbenchView::setSessionOrderMode(const QString& mode)
{
    confirmedSessionOrderIndex_ = qMax(0, sessionOrderMode_->findData(mode));
    const QSignalBlocker block(sessionOrderMode_);
    sessionOrderMode_->setCurrentIndex(confirmedSessionOrderIndex_);
}

void WorkbenchView::requestSessionReorder(const QString& sourceId, const QString& targetId, bool before)
{
    if (historyRequired_ || historyLoading_ || sessionCatalogDirty_) return;
    const auto* source = sessionItems_.value(sourceId);
    const auto* target = sessionItems_.value(targetId);
    if (canReorder(source, target) && sessions_->visualItemRect(source).isValid() && sessions_->visualItemRect(target).isValid())
        emit sessionReorderRequested(sourceId, targetId, before);
}

void WorkbenchView::setSessionCatalogLayout(const QString& mode, const QStringList& collapsedWorkspaceIds)
{
    const auto index = qMax(0, sessionCatalogMode_->findData(mode));
    const QSet<QString> collapsed(collapsedWorkspaceIds.cbegin(), collapsedWorkspaceIds.cend());
    if (index == sessionCatalogMode_->currentIndex() && collapsed == collapsedWorkspaceIds_) return;
    const QSignalBlocker block(sessionCatalogMode_);
    sessionCatalogMode_->setCurrentIndex(index);
    collapsedWorkspaceIds_ = collapsed;
    rebuildSessionCatalog();
}

void WorkbenchView::notifySessionCatalogLayout()
{
    QStringList collapsed = collapsedWorkspaceIds_.values();
    collapsed.sort(Qt::CaseSensitive);
    emit sessionCatalogLayoutRequested(sessionCatalogMode_->currentData().toString(), collapsed);
}

void WorkbenchView::rebuildSessionCatalog()
{
    const QSignalBlocker block(sessions_);
    auto* scrollbar = sessions_->verticalScrollBar();
    const int scrollPosition = scrollbar->value();
    sessions_->clear();
    sessionItems_.clear();
    sessionCatalogDirty_ = false;

    const auto mode = sessionCatalogMode_->currentData().toString();
    const bool grouped = mode != QStringLiteral("flat");
    sessions_->setRootIsDecorated(grouped);
    QHash<QString, QTreeWidgetItem*> workspaceItems;
    if (grouped) {
        QVector<CatalogWorkspace> roots;
        QSet<QString> registered;
        for (const auto& workspace : workspaces_) {
            roots.append({workspace.id, workspace.rootPath});
            registered.insert(workspace.id);
        }
        const auto parents = mode == QStringLiteral("tree") ? workspaceCatalogParents(roots) : QHash<QString, QString>{};
        QSet<QString> visible;
        if (!archivedSessions_->isChecked() && sessionSearch_->text().trimmed().isEmpty()) {
            if (allWorkspaces_) visible = registered;
            else visible.insert(selectedWorkspace_);
        }
        for (const auto& session : catalogSessions_)
            visible.insert(registered.contains(session.workspaceId) ? session.workspaceId : QString{});
        const auto matching = visible;
        for (const auto& workspace : matching) {
            for (auto parent = parents.value(workspace); !parent.isEmpty() && !visible.contains(parent);
                 parent = parents.value(parent)) visible.insert(parent);
        }
        const auto addWorkspace = [&](const QString& id, const QString& title) {
            auto* item = new QTreeWidgetItem;
            item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
            item->setData(0, workspaceHeaderRole, id);
            item->setText(0, title);
            item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(title.toHtmlEscaped()));
            auto font = sessions_->font();
            font.setBold(true);
            item->setFont(0, font);
            workspaceItems.insert(id, item);
        };
        for (const auto& workspace : workspaces_)
            if (visible.contains(workspace.id)) addWorkspace(workspace.id, workspace.title);
        for (const auto& workspace : workspaces_) {
            if (auto* item = workspaceItems.value(workspace.id)) {
                if (auto* parent = workspaceItems.value(parents.value(workspace.id))) parent->addChild(item);
                else sessions_->addTopLevelItem(item);
            }
        }
        if (visible.contains(QString{})) {
            addWorkspace({}, tr("未分组"));
            sessions_->addTopLevelItem(workspaceItems.value(QString{}));
        }
    }
    for (const auto& session : catalogSessions_) {
        auto* item = new QTreeWidgetItem;
        item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
        auto* group = workspaceItems.value(session.workspaceId, workspaceItems.value(QString{}));
        if (group) group->addChild(item);
        else sessions_->addTopLevelItem(item);
        const auto displayTitle = session.title.isEmpty() ? tr("新会话") : session.title;
        const auto rowTitle = session.pinned ? tr("置顶 · %1").arg(displayTitle) : displayTitle;
        item->setText(0, session.running ? tr("%1 · 生成中").arg(rowTitle) : rowTitle);
        item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(displayTitle.toHtmlEscaped()));
        item->setData(0, Qt::UserRole, session.id);
        item->setData(0, Qt::UserRole + 1, displayTitle);
        item->setData(0, Qt::UserRole + 2, session.pinned);
        item->setData(0, Qt::UserRole + 3, session.archived);
        item->setData(0, Qt::UserRole + 4, session.workspaceId);
        sessionItems_.insert(session.id, item);
    }
    for (auto it = workspaceItems.cbegin(); it != workspaceItems.cend(); ++it)
        it.value()->setExpanded(!collapsedWorkspaceIds_.contains(it.key()));
    sessions_->doItemsLayout();
    selectCatalogSession();
    scrollbar->setValue(scrollPosition);
}

void WorkbenchView::selectCatalogSession(QTreeWidgetItem* expandedWorkspace)
{
    auto* item = sessionItems_.value(activeId_);
    bool insideExpansion = false;
    for (auto* parent = item ? item->parent() : nullptr; parent; parent = parent->parent()) {
        if (!parent->isExpanded()) { item = nullptr; break; }
        insideExpansion |= parent == expandedWorkspace;
    }
    auto* current = sessions_->currentItem();
    if (expandedWorkspace && (!item || !insideExpansion || (current && current->data(0, Qt::UserRole).isValid()))) return;
    const QSignalBlocker block(sessions_);
    if (expandedWorkspace && current) {
        // Keep the keyboard cursor on the workspace header when showing its active conversation.
        sessions_->clearSelection();
        item->setSelected(true);
    } else {
        sessions_->setCurrentItem(item);
    }
}

void WorkbenchView::revealCatalogSession(const QString& session)
{
    auto* item = sessionItems_.value(session);
    if (!item) return;
    bool expanded = false;
    {
        const QSignalBlocker block(sessions_);
        for (auto* parent = item->parent(); parent; parent = parent->parent()) {
            expanded = collapsedWorkspaceIds_.remove(parent->data(0, workspaceHeaderRole).toString()) || expanded;
            parent->setExpanded(true);
        }
        sessions_->setCurrentItem(item);
        sessions_->scrollToItem(item);
    }
    if (expanded) notifySessionCatalogLayout();
}

void WorkbenchView::sessionMenu(const QPoint& point)
{
    auto* item = sessions_->itemAt(point);
    if (!item) return;
    const auto anchor = sessions_->viewport()->mapToGlobal(point);
    const auto workspace = item->data(0, workspaceHeaderRole);
    if (workspace.isValid()) {
        if (!workspace.toString().isEmpty()) showWorkspaceMenu(workspace.toString(), item->text(0), anchor);
        return;
    }
    const auto id = item->data(0, Qt::UserRole).toString();
    if (id.isEmpty()) return;
    const auto title = item->data(0, Qt::UserRole + 1).toString();
    const bool pinned = item->data(0, Qt::UserRole + 2).toBool();
    const bool archived = item->data(0, Qt::UserRole + 3).toBool();
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("重命名…"), this, [this, id, title] {
        auto* input = new QInputDialog(this);
        input->setAttribute(Qt::WA_DeleteOnClose);
        input->setObjectName("loomAiRenameDialog");
        input->setWindowTitle(tr("重命名会话"));
        input->setLabelText(tr("会话标题"));
        input->setTextValue(title);
        connect(input, &QInputDialog::textValueSelected, this, [this, id](const QString& text) {
            if (!text.trimmed().isEmpty()) emit renameSessionRequested(id, text.trimmed());
        });
        input->open();
    })->setObjectName("loomAiRename");
    menu->addAction(pinned ? tr("取消置顶") : tr("置顶"), this, [this, id, pinned] {
        emit pinSessionRequested(id, !pinned);
    })->setObjectName("loomAiPin");
    menu->addAction(archived ? tr("从归档恢复") : tr("归档"), this, [this, id, archived] {
        emit archiveSessionRequested(id, !archived);
    })->setObjectName("loomAiArchive");
    for (const bool before : {true, false}) {
        const auto target = sessionId(adjacentSession(sessions_, item, before));
        auto* action = menu->addAction(before ? tr("上移") : tr("下移"), this, [this, id, target, before] {
            if (sessionId(adjacentSession(sessions_, sessionItems_.value(id), before)) == target)
                requestSessionReorder(id, target, before);
        });
        action->setObjectName(before ? QStringLiteral("loomAiMoveSessionUp") : QStringLiteral("loomAiMoveSessionDown"));
        action->setEnabled(!target.isEmpty() && !historyRequired_ && !historyLoading_);
    }
    appendWorkspaceMoves(*menu, id, item->data(0, Qt::UserRole + 4).toString());
    menu->addAction(tr("复制会话 ID"), this, [this, id] {
        QGuiApplication::clipboard()->setText(id);
        showStatus(tr("已复制会话 ID"));
    })->setObjectName("loomAiCopySessionId");
    menu->popup(anchor);
}

void WorkbenchView::setCatalogFilter(const QString& title, bool archived)
{
    const bool archiveChanged = archivedSessions_->isChecked() != archived;
    if (title != sessionSearch_->text() || archiveChanged) sessionCatalogDirty_ = true;
    if (archiveChanged) {
        closeReportPreview();
        closeHistorySearch();
        closeHistoryImage();
        dismissWorkspaceReadArtifact();
        revokeHistoryAttachmentApproval(activeId_);
        closeDelegatedReview();
        closeDeliverables();
        closeConversationStatistics();
    }
    const QSignalBlocker a(archivedSessions_), b(sessionSearch_);
    archivedSessions_->setChecked(archived);
    sessionSearch_->setText(title);
    if (archiveChanged) updateControls();
}

void WorkbenchView::setWorkspaces(const QVector<WorkspaceSummary>& groups, const QString& id, bool all)
{
    const bool scopeChanged = selectedWorkspace_ != id || allWorkspaces_ != all;
    if (groups != workspaces_ || scopeChanged) sessionCatalogDirty_ = true;
    if (scopeChanged) {
        closeReportPreview();
        closeWorkflowScheduleEditor();
        closeWorkflowSchedules();
        closeHistorySearch();
        closeHistoryImage();
        dismissWorkspaceReadArtifact();
        revokeHistoryAttachmentApproval(activeId_);
        closeDelegatedReview();
        closeDeliverables();
        closeConversationStatistics();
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
    if (scopeChanged) updateControls();
}

void WorkbenchView::showWorkspaceActions()
{
    showWorkspaceMenu(selectedWorkspace_, workspaceSelector_->currentText(),
                      workspaceActions_->mapToGlobal(QPoint(0, workspaceActions_->height())));
}

void WorkbenchView::showWorkspaceMenu(const QString& id, const QString& name, const QPoint& anchor)
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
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
        menu->addAction(tr("重命名工作区…"), this, [edit, id, name] { edit(id, name); })
            ->setObjectName("loomAiRenameWorkspace");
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
        })->setObjectName("loomAiRemoveWorkspace");
    }
    menu->popup(anchor);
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

void WorkbenchView::setIndexedHistorySearch(bool enabled)
{
    indexedHistorySearch_ = enabled;
    if (!historySearchDialog_) return;
    auto* toggle = historySearchDialog_->findChild<QCheckBox*>("loomAiIndexedHistorySearch");
    const QSignalBlocker blocker(toggle);
    toggle->setChecked(enabled);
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
    auto* indexed = new QCheckBox(tr("使用本地全文索引"), dialog);
    indexed->setObjectName("loomAiIndexedHistorySearch");
    indexed->setChecked(indexedHistorySearch_);
    const auto indexHelp = tr("按相关度排列提问和已完成的回答。索引保存在内存中，较短的查询使用字面匹配。");
    indexed->setToolTip(indexHelp);
    indexed->setAccessibleDescription(indexHelp);
    layout->addWidget(indexed);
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
    const auto queueSearch = [this, query, timer, list, status] {
        emit historySearchRequested({}, {});
        searchRequest_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        list->clear();
        timer->stop();
        status->clear();
        if (!query->text().simplified().isEmpty()) { status->setText(tr("正在搜索…")); timer->start(); }
    };
    connect(query, &QLineEdit::textChanged, dialog, queueSearch);
    connect(indexed, &QCheckBox::toggled, dialog, [this, queueSearch](bool enabled) {
        indexedHistorySearch_ = enabled;
        queueSearch();
        emit indexedHistorySearchRequested(enabled);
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

void WorkbenchView::setHistorySearchResults(const QString& request, const QVector<HistorySearchHit>& hits, const QString& error,
                                            HistorySearchOrder order)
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
    if (!error.isEmpty()) status->setText(error);
    else if (order == HistorySearchOrder::LiteralFallback)
        status->setText(hits.isEmpty() ? tr("字面匹配未找到消息") : tr("字面匹配显示 %1 条结果").arg(hits.size()));
    else if (hits.isEmpty()) status->setText(tr("没有匹配的消息"));
    else if (order == HistorySearchOrder::Relevance) status->setText(tr("按相关度显示 %1 条结果").arg(hits.size()));
    else status->setText(tr("显示 %1 条结果").arg(hits.size()));
    if (!hits.isEmpty()) list->setCurrentRow(0);
}

void WorkbenchView::revealHistoryHit(const QString& session, const QString& run, bool answer)
{
    if (activeId_ != session || transcriptSession_ != session) return;
    closeDelegatedReview();
    revealCatalogSession(session);
    auto* find = findChild<QPushButton*>("loomAiFindToggle");
    find->setChecked(true);
    navigation_->parentWidget()->layout()->activate();
    navigation_->reveal(answer ? run : QStringLiteral("question-") + run);
}

void WorkbenchView::closeDeliverables()
{
    if (!deliverablesDialog_) return;
    const auto dialog = deliverablesDialog_;
    deliverablesDialog_.clear();
    dialog->reject();
}

void WorkbenchView::updateDeliverables()
{
    const bool current = !historyRequired_ && !activeId_.isEmpty() && transcriptSession_ == activeId_;
    const bool available = current && std::any_of(messages_.cbegin(), messages_.cend(), isDeliverable);
    deliverablesButton_->setVisible(available);
    deliverablesButton_->setEnabled(available && !historyLoading_);
    if (!available) closeDeliverables();
    if (!deliverablesDialog_) return;

    auto* list = deliverablesDialog_->findChild<QListWidget*>("loomAiDeliverableList");
    auto* preview = deliverablesDialog_->findChild<QPushButton*>("loomAiPreviewDeliverable");
    auto* reveal = deliverablesDialog_->findChild<QPushButton*>("loomAiRevealDeliverable");
    list->setEnabled(!historyLoading_);
    preview->setEnabled(!historyLoading_);
    reveal->setEnabled(!historyLoading_);
    if (historyLoading_) return;

    const auto selected = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : QString{};
    QListWidgetItem* selection = nullptr;
    const QSignalBlocker blockSelection(list);
    list->clear();
    for (const auto& message : messages_) {
        if (!isDeliverable(message)) continue;
        const auto title = message.deliverable == DeliverableKind::Plan ? tr("计划") :
            message.deliverable == DeliverableKind::WorkflowReport ? tr("工作流报告") : tr("资料摘要");
        const auto snippet = list->fontMetrics().elidedText(message.text.simplified(), Qt::ElideRight, 420);
        auto* row = new QListWidgetItem(tr("%1\n%2").arg(title, snippet), list);
        row->setData(Qt::UserRole, message.runId);
        if (message.runId == selected) selection = row;
    }
    if (!selection && !selected.isEmpty()) closeReportPreview(deliverablesDialog_);
    list->setCurrentItem(selection ? selection : list->item(0));
}

void WorkbenchView::openDeliverables()
{
    if (deliverablesDialog_ || !deliverablesButton_->isVisible() || !deliverablesButton_->isEnabled()) return;
    const auto session = activeId_;
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiDeliverablesDialog"));
    dialog->setWindowTitle(tr("会话交付物"));
    dialog->resize(540, 380);
    deliverablesDialog_ = dialog;
    auto* layout = new QVBoxLayout(dialog);
    auto* list = new QListWidget(dialog);
    list->setObjectName(QStringLiteral("loomAiDeliverableList"));
    list->setAccessibleName(tr("会话交付物"));
    layout->addWidget(list, 1);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* preview = actions->addButton(tr("预览或导出报告…"), QDialogButtonBox::ActionRole);
    preview->setObjectName(QStringLiteral("loomAiPreviewDeliverable"));
    auto* reveal = actions->addButton(tr("定位原轮次"), QDialogButtonBox::ActionRole);
    reveal->setObjectName(QStringLiteral("loomAiRevealDeliverable"));
    layout->addWidget(actions);

    auto currentSelection = [this, dialog, list, session]() -> const Message* {
        if (deliverablesDialog_ != dialog || !dialog->isVisible() || historyLoading_ || historyRequired_ ||
            session != activeId_ || session != transcriptSession_ || !list->currentItem()) return nullptr;
        const auto run = list->currentItem()->data(Qt::UserRole).toString();
        const auto message = std::find_if(messages_.cbegin(), messages_.cend(), [&](const Message& item) {
            return item.runId == run && isDeliverable(item);
        });
        return message == messages_.cend() ? nullptr : &*message;
    };
    auto openReport = [this, dialog, currentSelection] {
        if (const auto* message = currentSelection()) showReport(*message, dialog);
    };
    connect(preview, &QPushButton::clicked, dialog, openReport);
    connect(list, &QListWidget::itemActivated, dialog, openReport);
    connect(list, &QListWidget::currentItemChanged, dialog, [this, dialog] { closeReportPreview(dialog); });
    connect(reveal, &QPushButton::clicked, dialog, [this, dialog, session, currentSelection] {
        const auto* message = currentSelection();
        if (!message) return;
        const auto run = message->runId;
        dialog->accept();
        revealHistoryHit(session, run, true);
    });
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (deliverablesDialog_ == dialog) deliverablesDialog_.clear();
    });
    updateDeliverables();
    dialog->open();
    list->setFocus();
}
}
