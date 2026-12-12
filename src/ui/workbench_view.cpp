#include "workbench_view.hpp"
#include "conversation_diagnostics_dialog.hpp"
#include "local_markdown_browser.hpp"
#include "report_pdf.hpp"
#include "../history/history_store.hpp"
#include "../image_input_limits.hpp"
#include "../model/model_gateway.hpp"
#include "../skill_scope.hpp"
#include <loom_ai/skill_routing.hpp>
#include "composer_menu.hpp"
#include "transcript_navigation.hpp"
#include "plan_checklist.hpp"

#include <QAbstractTextDocumentLayout>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSaveFile>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <QtMath>
#include <algorithm>

namespace loom::ai::ui {
namespace {

QLabel* plainLabel(const QString& text, QWidget* parent = nullptr)
{
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QString reportMarkdown(const Message& message)
{
    QString markdown = message.text;
    if (!markdown.endsWith('\n')) markdown += '\n';
    if (!message.references.isEmpty()) {
        markdown += QStringLiteral("\n## ") + WorkbenchView::tr("引用资料") + QStringLiteral("\n\n");
        for (const auto& ref : message.references) {
            // Indented literals preserve filenames as text even if they contain Markdown syntax.
            markdown += QStringLiteral("    ") + ref.label.simplified();
            if (!ref.materialId.isEmpty()) markdown += QStringLiteral(" · ") + ref.materialId.simplified();
            markdown += '\n';
        }
    }
    return markdown;
}

bool saveMarkdownReport(const QString& path, const QString& markdown)
{
    QSaveFile file(path);
    const auto bytes = markdown.toUtf8();
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

class MarkdownView final : public LocalMarkdownBrowser {
public:
    explicit MarkdownView(const QString& text)
    {
        setFrameShape(QFrame::NoFrame);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setStyleSheet(QStringLiteral("QTextBrowser { background: transparent; border: 0; }"));
        document()->setDocumentMargin(0);
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this](const QSizeF& size) {
                    setFixedHeight(qMax(fontMetrics().height(), qCeil(size.height()) + 2));
                });
        showMarkdown(text);
    }
};

bool sameTranscript(const QVector<Message>& previous, const QVector<Message>& next)
{
    if (previous.size() != next.size()) return false;
    for (int i = 0; i < previous.size(); ++i) {
        const auto& a = previous.at(i);
        const auto& b = next.at(i);
        if (a.kind != b.kind || a.text != b.text || a.detail != b.detail || a.runId != b.runId || a.retryTaskId != b.retryTaskId
            || a.workspaceReview != b.workspaceReview || a.workspaceSearch != b.workspaceSearch
            || a.hasWorkspaceSearchArtifact != b.hasWorkspaceSearchArtifact
            || a.workspaceSearchRequiresLookup != b.workspaceSearchRequiresLookup || a.imageName != b.imageName
            || a.hasWorkspaceReadArtifact != b.hasWorkspaceReadArtifact
            || a.delegatedReviewChildId != b.delegatedReviewChildId || a.deliverable != b.deliverable
            || a.references.size() != b.references.size() || a.planSteps != b.planSteps || !(a.workflow == b.workflow)
            || a.teamResults != b.teamResults) return false;
        for (int j = 0; j < a.references.size(); ++j) {
            if (a.references.at(j).label != b.references.at(j).label
                || a.references.at(j).text != b.references.at(j).text
                || a.references.at(j).materialId != b.references.at(j).materialId) return false;
        }
    }
    return true;
}

bool hasDelegatedReview(const Message& message)
{
    return message.kind == Message::Kind::Assistant && !message.runId.isEmpty() &&
           !message.delegatedReviewChildId.isEmpty() && !message.text.trimmed().isEmpty();
}

bool hasTeamResults(const Message& message)
{
    return message.kind != Message::Kind::Tool && !message.runId.isEmpty() && !message.teamResults.isEmpty();
}

QString teamRoleTitle(loom_ai::ports::TeamTextRole role)
{
    switch (role) {
    case loom_ai::ports::TeamTextRole::Reviewer: return WorkbenchView::tr("文字审阅");
    case loom_ai::ports::TeamTextRole::Summarizer: return WorkbenchView::tr("结构化摘要");
    }
    return {};
}

QString teamResultStatus(const QString& status)
{
    if (status == QStringLiteral("completed")) return WorkbenchView::tr("已完成");
    if (status == QStringLiteral("failed")) return WorkbenchView::tr("失败");
    if (status == QStringLiteral("cancelled")) return WorkbenchView::tr("已取消");
    if (status == QStringLiteral("interrupted")) return WorkbenchView::tr("已中断");
    return {};
}

QString teamProgressStatus(loom_ai::ports::WorkflowStatus status)
{
    using Status = loom_ai::ports::WorkflowStatus;
    switch (status) {
    case Status::Pending: return WorkbenchView::tr("等待认领");
    case Status::Running: return WorkbenchView::tr("运行中");
    case Status::Completed: return WorkbenchView::tr("已完成");
    case Status::Failed: return WorkbenchView::tr("失败");
    case Status::Cancelled: return WorkbenchView::tr("已取消");
    case Status::Interrupted: return WorkbenchView::tr("已中断");
    }
    return {};
}

QString teamResultError(const QString& error)
{
    if (error == QStringLiteral("refused")) return WorkbenchView::tr("模型拒绝了本次请求。");
    if (error == QStringLiteral("unavailable")) return WorkbenchView::tr("模型服务不可用。");
    if (error == QStringLiteral("invalid_reply")) return WorkbenchView::tr("模型回复未通过核验。");
    if (error == QStringLiteral("model_failed")) return WorkbenchView::tr("模型调用失败。");
    return {};
}

QImage decodeHistoryImage(const QByteArray& bytes)
{
    static const auto png = QByteArray::fromHex("89504e470d0a1a0a");
    static const auto jpeg = QByteArray::fromHex("ffd8ff");
    if (bytes.size() > loom_ai::maxModelImageBytes) return {};
    const QByteArray format = bytes.startsWith(png) ? QByteArray("png") :
                              bytes.startsWith(jpeg) ? QByteArray("jpeg") : QByteArray{};
    if (format.isEmpty()) return {};
    QBuffer input;
    input.setData(bytes);
    if (!input.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&input, format);
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > loom_ai::maxModelImageSide || size.height() > loom_ai::maxModelImageSide ||
        qint64(size.width()) * size.height() > loom_ai::maxModelImagePixels) return {};
    const auto image = reader.read();
    return image.size() == size ? image : QImage{};
}

QString providerLabel(const QString& id)
{
    return id == QStringLiteral("vllm") ? QObject::tr("本机 vLLM") : QObject::tr("离线重放");
}

} // namespace

WorkbenchView::WorkbenchView(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("loomAiWorkbench"));
    buildPage();
    setModelSettings(modelSettings_);
    setAgentAvailable(false);
    updateControls();
}

void WorkbenchView::buildPage()
{
    setStyleSheet(QStringLiteral(
        "QWidget#loomAiWorkbench { background: palette(base); }"
        "QFrame#loomAiSidebar { background: palette(window); border-right: 1px solid palette(mid); }"
        "QTreeWidget#loomAiSessions { background: transparent; border: 0; outline: 0; }"
        "QTreeWidget#loomAiSessions::item { padding: 7px 6px; }"
        "QLabel#loomAiTitle { font-weight: 600; }"
        "QFrame#loomAiComposer, QFrame#loomAiApproval, QFrame#loomAiPlanReview, QFrame#loomAiUserQuestion { border: 1px solid palette(mid);"
        " border-radius: 10px; background: palette(base); }"
        "QPlainTextEdit#loomAiPrompt { border: 0; background: transparent; }"
        "QFrame#loomAiUserBubble { background: palette(alternate-base); border-radius: 9px; }"
        "QPushButton#loomAiSend:enabled { background: palette(highlight);"
        " color: palette(highlighted-text); border: 1px solid palette(highlight); border-radius: 5px; padding: 4px 12px; }"));

    auto* split = pageLayout_ = new QHBoxLayout(this);
    split->setContentsMargins(0, 0, 0, 0);
    split->setSpacing(0);

    auto* sidebar = new QFrame(this);
    sidebar->setObjectName(QStringLiteral("loomAiSidebar"));
    sidebar->setMinimumWidth(156);
    sidebar->setMaximumWidth(218);
    auto* navigation = new QVBoxLayout(sidebar);
    navigation->setContentsMargins(12, 14, 12, 12);
    navigation->setSpacing(8);
    newSession_ = new QPushButton(tr("新建会话"), sidebar);
    newSession_->setObjectName(QStringLiteral("loomAiNew"));
    navigation->addWidget(newSession_);
    buildWorkspaceSelector(*navigation, sidebar);
    auto* search = sessionSearch_ = new QLineEdit(sidebar);
    search->setObjectName("loomAiCatalogSearch");
    search->setPlaceholderText(tr("搜索会话标题"));
    search->setAccessibleName(tr("搜索会话标题"));
    search->setClearButtonEnabled(true);
    navigation->addWidget(search);
    auto* archived = archivedSessions_ = new QCheckBox(tr("已归档"), sidebar);
    archived->setObjectName("loomAiCatalogArchived");
    navigation->addWidget(archived);
    auto filter = [this, search, archived] {
        sessionCatalogDirty_ = true;
        emit catalogFilterRequested(search->text(), archived->isChecked());
    };
    connect(search, &QLineEdit::textChanged, this, filter);
    connect(archived, &QCheckBox::toggled, this, [this, filter] {
        setPlanReview(std::nullopt);
        setUserQuestion(std::nullopt);
        closeReportPreview();
        closeHistorySearch();
        closeHistoryImage();
        dismissWorkspaceReadArtifact();
        revokeHistoryAttachmentApproval(activeId_);
        setTeamProgress(activeId_, teamProgressRun_, {});
        closeDelegatedReview();
        closeDeliverables();
        closeConversationStatistics();
        updateControls();
        filter();
    });
    buildSessionCatalog(*navigation, sidebar);
    openHistory_ = new QPushButton(tr("打开任务历史…"), sidebar);
    openHistory_->setObjectName(QStringLiteral("loomAiOpenHistory"));
    navigation->addWidget(openHistory_);
    split->addWidget(sidebar);

    conversationStack_ = new QStackedWidget(this);
    auto* main = parentConversationPage_ = new QWidget(conversationStack_);
    auto* pane = new QVBoxLayout(main);
    pane->setContentsMargins(24, 14, 24, 14);
    pane->setSpacing(8);
    auto* header = new QHBoxLayout;
    auto* toggle = sidebarToggle_ = new QPushButton(tr("会话"), main);
    toggle->setCheckable(true);
    toggle->setChecked(true);
    toggle->setToolTip(tr("展开或折叠会话侧栏"));
    title_ = plainLabel(tr("新会话"), main);
    title_->setObjectName(QStringLiteral("loomAiTitle"));
    header->addWidget(toggle);
    header->addWidget(title_, 1);
    remindersButton_ = new QPushButton(tr("提醒"), main);
    remindersButton_->setObjectName("loomAiReminders");
    remindersButton_->hide();
    header->addWidget(remindersButton_);
    connect(remindersButton_, &QPushButton::clicked, this, &WorkbenchView::remindersRequested);
    scheduledWorkflowButton_ = new QPushButton(tr("定时摘要"), main);
    scheduledWorkflowButton_->setObjectName("loomAiScheduledWorkflows");
    scheduledWorkflowButton_->hide();
    header->addWidget(scheduledWorkflowButton_);
    connect(scheduledWorkflowButton_, &QPushButton::clicked, this, &WorkbenchView::openScheduledWorkflows);
    workflowSchedulesButton_ = new QPushButton(tr("工作流预约"), main);
    workflowSchedulesButton_->setObjectName(QStringLiteral("loomAiWorkflowSchedules"));
    workflowSchedulesButton_->hide();
    header->addWidget(workflowSchedulesButton_);
    connect(workflowSchedulesButton_, &QPushButton::clicked, this, &WorkbenchView::openWorkflowSchedules);
    goalButton_ = new QPushButton(tr("目标"), main);
    goalButton_->setObjectName("loomAiGoal");
    goalButton_->hide();
    header->addWidget(goalButton_);
    connect(goalButton_, &QPushButton::clicked, this, &WorkbenchView::openGoal);
    summaryButton_ = new QPushButton(tr("会话摘要"), main);
    summaryButton_->setObjectName("loomAiContextSummary");
    summaryButton_->hide();
    header->addWidget(summaryButton_);
    connect(summaryButton_, &QPushButton::clicked, this, [this] { emit contextSummaryOpenRequested(activeId_); });
    delegatedReviewsButton_ = new QPushButton(tr("子会话"), main);
    delegatedReviewsButton_->setObjectName(QStringLiteral("loomAiDelegatedReviews"));
    delegatedReviewsButton_->setToolTip(tr("查看当前会话的子会话"));
    delegatedReviewsButton_->hide();
    delegatedReviewsMenu_ = new QMenu(this);
    delegatedReviewsMenu_->setObjectName(QStringLiteral("loomAiDelegatedReviewCatalog"));
    header->addWidget(delegatedReviewsButton_);
    connect(delegatedReviewsButton_, &QPushButton::clicked, this, [this] { openDelegatedReviewCatalog(delegatedReviewsButton_); });
    deliverablesButton_ = new QPushButton(tr("交付物"), main);
    deliverablesButton_->setObjectName(QStringLiteral("loomAiDeliverables"));
    deliverablesButton_->setToolTip(tr("查看当前会话中的计划和资料摘要"));
    deliverablesButton_->hide();
    header->addWidget(deliverablesButton_);
    connect(deliverablesButton_, &QPushButton::clicked, this, &WorkbenchView::openDeliverables);
    statisticsButton_ = new QPushButton(tr("会话统计"), main);
    statisticsButton_->setObjectName(QStringLiteral("loomAiConversationStatistics"));
    statisticsButton_->hide();
    header->addWidget(statisticsButton_);
    buildConversationStatistics();
    auto* find = new QPushButton(tr("目录与查找"), main);
    find->setObjectName("loomAiFindToggle");
    find->setCheckable(true);
    find->setToolTip(tr("查找会话消息（Ctrl+F）"));
    header->addWidget(find);
    pane->addLayout(header);

    scroll_ = new QScrollArea(main);
    scroll_->setObjectName("loomAiTranscriptScroll");
    navigation_ = new TranscriptNavigation(scroll_, [this] { ++scrollRevision_; }, main);
    pane->addWidget(navigation_);
    navigation_->hide();
    connect(find, &QPushButton::toggled, this, [this](bool open) {
        navigation_->setVisible(open);
        if (open) navigation_->focusQuery();
        else { navigation_->clearHighlight(); prompt_->setFocus(); }
    });
    auto* findShortcut = new QShortcut(QKeySequence::Find, this);
    findShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findShortcut, &QShortcut::activated, this, [this, find] {
        if (delegatedReviewPage_) return;
        find->setChecked(true);
        navigation_->focusQuery();
    });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), navigation_);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, find, [find] { find->setChecked(false); });
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    content->setBackgroundRole(QPalette::Base);
    content->setAutoFillBackground(true);
    messagesLayout_ = new QVBoxLayout(content);
    messagesLayout_->setContentsMargins(4, 12, 4, 12);
    messagesLayout_->setSpacing(14);
    emptyMessage_ = plainLabel(tr("在下方输入第一条消息"), content);
    emptyMessage_->setAlignment(Qt::AlignHCenter);
    messagesLayout_->addWidget(emptyMessage_);
    draftReply_ = plainLabel({}, content);
    draftReply_->setObjectName(QStringLiteral("loomAiStreamDraft"));
    draftReply_->hide();
    messagesLayout_->addWidget(draftReply_);
    messagesLayout_->addStretch();
    scroll_->setWidget(content);
    pane->addWidget(scroll_, 1);

    status_ = plainLabel({}, main);
    status_->setObjectName(QStringLiteral("loomAiStatus"));
    status_->hide();
    pane->addWidget(status_);
    buildApproval(*pane);
    questionCard_ = new UserQuestionCard(main);
    pane->addWidget(questionCard_);
    buildComposer(*pane);
    connect(questionCard_, &UserQuestionCard::submitted, this, [this](const QString& runId, const loom_ai::ports::UserQuestionSubmission& answer) {
        const auto* current = questionCard_->currentQuestion();
        if (current && current->canAnswer && current->batch.scope.runId == runId && current->digest == answer.batchSha256 &&
            questionCard_->isVisible() && !archivedSessions_->isChecked() && userQuestionScopeCurrent(current->batch.scope))
            emit userQuestionSubmitted(runId, answer);
    });
    connect(questionCard_, &UserQuestionCard::cancelled, this, [this](const QString& runId, const QByteArray& digest) {
        const auto* current = questionCard_->currentQuestion();
        if (current && current->canCancel && current->batch.scope.runId == runId && current->digest == digest &&
            questionCard_->isVisible() && !archivedSessions_->isChecked() && userQuestionScopeCurrent(current->batch.scope))
            emit userQuestionCancelled(runId, digest);
    });
    conversationStack_->addWidget(main);
    split->addWidget(conversationStack_, 2);
    fileBrowser_ = new WorkspaceBrowser(this);
    split->addWidget(fileBrowser_, 1);
    connect(fileBrowser_, &WorkspaceBrowser::directorySelectionChanged, this, &WorkbenchView::updateControls);
    reviewPane_ = new WorkspaceReviewPane(this);
    split->addWidget(reviewPane_, 1);
    connect(browseFiles_, &QPushButton::clicked, reviewPane_, &QWidget::hide);
    connect(fileBrowser_, &WorkspaceBrowser::attachRequested, this, &WorkbenchView::selectWorkspaceAttachment);
    connect(fileBrowser_, &WorkspaceBrowser::rootRequested, this, [this](const QString& path) {
        if (!contributedBrowser_) emit workspaceRootRequested(fileScope_.workspaceId, path);
    });

    connect(toggle, &QPushButton::toggled, sidebar, &QFrame::setVisible);
    connect(newSession_, &QPushButton::clicked, this, &WorkbenchView::newSessionRequested);
    connect(openHistory_, &QPushButton::clicked, this, &WorkbenchView::openHistoryRequested);
}

void WorkbenchView::buildApproval(QVBoxLayout& layout)
{
    approvalCard_ = new QFrame(this);
    approvalCard_->setObjectName(QStringLiteral("loomAiApproval"));
    auto* box = new QVBoxLayout(approvalCard_);
    approvalTitle_ = plainLabel({}, approvalCard_);
    approvalDetail_ = plainLabel({}, approvalCard_);
    box->addWidget(approvalTitle_);
    box->addWidget(approvalDetail_);
    approvalRetainReadArtifact_ = new QCheckBox(tr("仅在本地保留文件原文"), approvalCard_);
    approvalRetainReadArtifact_->setObjectName(QStringLiteral("loomAiRetainWorkspaceReadArtifact"));
    approvalRetainReadArtifact_->setToolTip(tr("模型仍只收到本次批准的节录"));
    approvalRetainReadArtifact_->hide();
    box->addWidget(approvalRetainReadArtifact_);

    auto* actions = new QHBoxLayout;
    auto* deny = new QPushButton(tr("拒绝"), approvalCard_);
    deny->setObjectName(QStringLiteral("loomAiDeny"));
    auto* allow = new QPushButton(tr("仅允许本次"), approvalCard_);
    allow->setObjectName(QStringLiteral("loomAiAllow"));
    actions->addStretch();
    actions->addWidget(deny);
    actions->addWidget(allow);
    box->addLayout(actions);
    layout.addWidget(approvalCard_);
    approvalCard_->hide();

    auto bindDecision = [this](QPushButton* button, bool decision) {
        connect(button, &QPushButton::pressed, this, [this] { pressedApproval_ = approval_.id; });
        connect(button, &QPushButton::clicked, this, [this, decision] {
            const auto id = pressedApproval_;
            pressedApproval_.clear();
            if (id.isEmpty() || id != approval_.id) return;
            if (approval_.canRetainReadArtifact)
                emit workspaceReadApprovalRequested(id, decision,
                    decision && workspaceReadArtifactAvailable_ && approvalRetainReadArtifact_->isChecked());
            else emit approvalRequested(id, decision);
        });
    };
    bindDecision(deny, false);
    bindDecision(allow, true);

    planReviewHost_ = new QWidget(this);
    auto* review = new QVBoxLayout(planReviewHost_);
    review->setContentsMargins(0, 0, 0, 0);
    layout.addWidget(planReviewHost_);
    planReviewHost_->hide();
}

void WorkbenchView::buildComposer(QVBoxLayout& layout)
{
    auto* composer = composerFrame_ = new QFrame(this);
    composer->setObjectName(QStringLiteral("loomAiComposer"));
    auto* box = new QVBoxLayout(composer);
    box->setContentsMargins(9, 6, 9, 7);
    box->setSpacing(4);
    auto* attachment = new QHBoxLayout;
    material_ = plainLabel({}, composer);
    material_->setObjectName(QStringLiteral("loomAiMaterial"));
    removeMaterial_ = new QPushButton(tr("移除"), composer);
    removeMaterial_->setObjectName(QStringLiteral("loomAiRemoveMaterial"));
    attachment->addWidget(material_, 1);
    attachment->addWidget(removeMaterial_);
    box->addLayout(attachment);

    reviewScope_ = plainLabel(tr("审阅范围：仅发送本轮输入的文字。"), composer);
    reviewScope_->setObjectName("loomAiDelegationScope");
    box->addWidget(reviewScope_);
    skillScope_ = plainLabel({}, composer);
    skillScope_->setWordWrap(true);
    skillScope_->setObjectName("loomAiSkillScope");
    box->addWidget(skillScope_);
    upload_ = new QCheckBox(composer);
    upload_->setObjectName(QStringLiteral("loomAiAllowMaterialUpload"));
    box->addWidget(upload_);
    prompt_ = new QPlainTextEdit(composer);
    prompt_->setObjectName(QStringLiteral("loomAiPrompt"));
    prompt_->setAccessibleName(tr("消息"));
    prompt_->setPlaceholderText(tr("输入消息，键入 / 选择操作，@ 引用目录或资料"));
    prompt_->setMaximumHeight(112);
    prompt_->setMinimumHeight(58);
    prompt_->setTabChangesFocus(true);
    composerMenu_ = new ComposerMenu(prompt_, [this](QChar trigger) {
        QVector<ComposerMenu::Choice> choices;
        if (historyRequired_) return choices;
        if (trigger == '/') {
            choices = {{"new", tr("/new　新建会话")}, {"sessions", tr("/sessions　搜索已有会话")},
                       {"file", tr("/attach　选取本地文档…")}, {"model", tr("/model　模型设置…")}};
            if (summaryCanGenerate_ || summaryStored_) choices.append({"compact", tr("/compact　会话摘要…")});
            if (goalState_.canOpen) choices.append({"goal", tr("/goal　会话目标…")});
            const bool workflow = canLaunchWorkflow();
            if (workflow) choices.append({"workflow", tr("/workflow　运行工作流…")});
            for (int index = 0; agentAvailable_ && !running_ && index < preset_->count(); ++index) {
                const auto token = preset_->itemData(index).toString();
                const auto command = loom_ai::ports::skillCommandName(token);
                static const QSet<QString> reserved{"new", "sessions", "attach", "model", "compact"};
                if (!command.isEmpty() && !reserved.contains(command.toLower()) &&
                    (!workflow || command.compare(QStringLiteral("workflow"), Qt::CaseInsensitive) != 0) &&
                    preset_->itemData(index, Qt::UserRole + 1).toBool())
                    choices.append({token, QStringLiteral("/%1　%2").arg(command, preset_->itemText(index))});
            }
        } else {
            choices.append({"file", tr("本地文档…")});
            if (canSendImage()) choices.append({"image", tr("本地图片…")});
            if (!historyLoading_ && transcriptSession_ == activeId_ && !activeId_.isEmpty()) {
                for (auto it = messages_.crbegin(); it != messages_.crend(); ++it) {
                    if (it->kind != Message::Kind::Assistant || it->runId.isEmpty() || it->text.isEmpty()) continue;
                    const auto preview = it->text.left(120).simplified().left(64);
                    choices.append({it->runId, tr("公开回答 · %1 · %2").arg(it->runId.left(8), preview)});
                }
            }
        }
        return choices;
    }, [this](const QString& action) {
        if (loom_ai::ports::isSkillPreset(action)) {
            const auto index = preset_->findData(action);
            if (agentAvailable_ && !running_ && index >= 0 && preset_->itemData(index, Qt::UserRole + 1).toBool()) {
                mode_->setCurrentIndex(mode_->findData(true));
                preset_->setCurrentIndex(index);
                emit presetRequested(activeId_, action);
                updateControls();
            }
        } else if (action == "compact") summaryButton_->click();
        else if (action == "goal") openGoal();
        else if (action == "workflow") openWorkflowTemplates();
        else if (action == "new") newSession_->click();
        else if (action == "sessions") {
            sidebarToggle_->setChecked(true);
            sessionSearch_->setFocus();
            sessionSearch_->selectAll();
        } else if (action == "file") chooseMaterial();
        else if (action == "image") chooseImage();
        else if (action == "model") openModelSettings();
        else {
            const auto found = std::find_if(messages_.cbegin(), messages_.cend(),
                [&](const Message& m) { return m.kind == Message::Kind::Assistant && m.runId == action; });
            if (found != messages_.cend()) chooseExcerpt(*found);
        }
    }, [this](quint64 request, const QString& relative) {
        if (fileScope_.available && !historyRequired_ && !historyLoading_ && !delegatedReviewPage_)
            emit directoryCandidatesRequested(request, fileScope_.workspaceId, fileScope_.root, relative);
        else composerMenu_->setDirectoryCandidates(request, {});
    }, [this] { emit directoryCandidatesCancelled(); },
       [this](int start, const QString& relative, const QString& mention) { chooseDirectoryMention(start, relative, mention); });
    buildDirectoryPresentation();
    box->addWidget(composerMenu_);
    box->addWidget(prompt_);
    reviewTurn_ = new QCheckBox(tr("记录本轮文件变更"), composer);
    reviewTurn_->setObjectName("loomAiReviewThisTurn");
    workspaceSearchScope_ = new QComboBox(composer);
    workspaceSearchScope_->setObjectName("loomAiWorkspaceSearchScope");
    workspaceSearchScope_->setAccessibleName(tr("本轮工作区检索范围"));
    workspaceSearchScope_->addItem(tr("检索整个工作区目录"));
    workspaceSearchScope_->addItem(tr("检索树中选定的子目录"));
    workspaceSearchScope_->hide();
    box->addWidget(workspaceSearchScope_);
    connect(workspaceSearchScope_, qOverload<int>(&QComboBox::currentIndexChanged), this, &WorkbenchView::updateControls);
    reviewTurn_->setToolTip(tr("在发送前与回答结束时比较已关联工作区的文本文件。结果仅在本地审阅。"));
    reviewTurn_->hide();
    box->addWidget(reviewTurn_);

    auto* actions = new QHBoxLayout;
    addMaterial_ = new QPushButton(tr("添加资料…"), composer);
    addMaterial_->setObjectName(QStringLiteral("loomAiAddMaterial"));
    addImage_ = new QPushButton(tr("添加图片…"), composer);
    addImage_->setObjectName(QStringLiteral("loomAiAddImage"));
    model_ = new QPushButton(composer);
    model_->setObjectName(QStringLiteral("loomAiModel"));
    mode_ = new QComboBox(composer);
    mode_->setObjectName(QStringLiteral("loomAiMode"));
    mode_->setAccessibleName(tr("问答模式"));
    mode_->addItem(tr("直接问答"), false);
    mode_->addItem(tr("Agent"), true);
    preset_ = new QComboBox(composer);
    preset_->setObjectName("loomAiAgentPreset");
    preset_->setAccessibleName(tr("Agent 预设"));
    workflowLauncher_ = new QPushButton(tr("工作流…"), composer);
    workflowLauncher_->setObjectName(QStringLiteral("loomAiWorkflowTemplates"));
    send_ = new QPushButton(tr("发送"), composer);
    send_->setObjectName(QStringLiteral("loomAiSend"));
    send_->setToolTip(tr("发送消息（Ctrl+Enter）"));
    stop_ = new QPushButton(tr("停止"), composer);
    stop_->setObjectName(QStringLiteral("loomAiStop"));
    actions->addWidget(addMaterial_);
    actions->addWidget(addImage_);
    actions->addWidget(model_);
    actions->addWidget(mode_);
    actions->addWidget(preset_);
    actions->addWidget(workflowLauncher_);
    actions->addStretch();
    actions->addWidget(send_);
    actions->addWidget(stop_);
    box->addLayout(actions);
    layout.addWidget(composer);

    connect(addMaterial_, &QPushButton::clicked, this, &WorkbenchView::chooseMaterial);
    connect(addImage_, &QPushButton::clicked, this, &WorkbenchView::chooseImage);
    connect(workflowLauncher_, &QPushButton::clicked, this, &WorkbenchView::openWorkflowTemplates);
    connect(removeMaterial_, &QPushButton::clicked, this, [this] {
        clearComposerAttachment(activeId_);
        updateControls();
    });
    connect(upload_, &QCheckBox::toggled, this, [this](bool enabled) {
        const auto origin = activeId_;
        auto& draft = drafts_[origin];
        if (enabled && ((draft.historyImage && !canUseHistoryImage(*draft.historyImage)) ||
                        (draft.readArtifact && !canUseWorkspaceReadArtifact(draft.readArtifact->source)))) {
            updateControls();
            return;
        }
        draft.upload = enabled;
        ++draft.revision;
        if (!enabled) notifyHistoryAttachmentApprovalRevoked(origin, draft.historyAttachment());
        updateControls();
    });
    connect(prompt_, &QPlainTextEdit::textChanged, this, [this] {
        auto& draft = drafts_[activeId_];
        draft.text = prompt_->toPlainText();
        ++draft.revision;
        updateDirectoryDraftHighlights();
        updateControls();
    });
    connect(model_, &QPushButton::clicked, this, &WorkbenchView::openModelSettings);
    connect(mode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        const auto origin = activeId_;
        auto& draft = drafts_[origin];
        if (draft.historyAttachment() != HistoryAttachment::None) revokeHistoryAttachmentApproval(origin);
        else if (draft.upload && (!draft.imagePath.isEmpty() || modelSettings_.autoCompactContext)) {
            draft.upload = false;
            ++draft.revision;
        }
        composerMenu_->refreshIfOpen();
        updateControls();
    });
    connect(preset_, QOverload<int>::of(&QComboBox::activated), this, [this] {
        if (preset_->currentData(Qt::UserRole + 1).toBool())
            emit presetRequested(activeId_, preset_->currentData().toString());
        updateControls();
    });
    connect(send_, &QPushButton::clicked, this, &WorkbenchView::submit);
    connect(stop_, &QPushButton::clicked, this, &WorkbenchView::stopRequested);
    auto* sendShortcut = new QShortcut(QKeySequence(Qt::CTRL + Qt::Key_Return), prompt_);
    sendShortcut->setContext(Qt::WidgetShortcut);
    connect(sendShortcut, &QShortcut::activated, this, &WorkbenchView::submit);
}

void WorkbenchView::setSessions(const QVector<SessionSummary>& sessions, const QString& activeId, const QString& activeTitle)
{
    const auto previous = activeId_;
    const bool changed = previous != activeId;
    if (changed) {
        setPlanReview(std::nullopt);
        setUserQuestion(std::nullopt);
        closeWorkflowForm();
        closeWorkflowSchedules();
        workflowDisclosures_.clear();
        closeReportPreview();
        setTeamProgress(previous, teamProgressRun_, {});
    }
    activeId_ = activeId;
    if (changed) revokeHistoryAttachmentApproval(previous);
    if (changed) invalidateWorkspaceBrowserSelection();
    if (catalogSessions_ != sessions) {
        catalogSessions_ = sessions;
        sessionCatalogDirty_ = true;
        for (const auto& session : sessions) {
            const auto draft = drafts_.constFind(session.id);
            if (draft == drafts_.cend()) continue;
            if ((draft->historyImage && (session.archived || session.workspaceId != draft->historyImage->workspace)) ||
                (draft->readArtifact && (session.archived || session.workspaceId != draft->readArtifact->source.workspace)))
                clearComposerAttachment(session.id);
        }
    }
    if (sessionCatalogDirty_) rebuildSessionCatalog();
    else if (changed) selectCatalogSession();
    const auto* active = sessionItems_.value(activeId_);
    if (changed && active && sessions_->currentItem() == active) sessions_->scrollToItem(active);
    title_->setText(active ? active->data(0, Qt::UserRole + 1).toString()
                          : (activeTitle.isEmpty() ? tr("新会话") : activeTitle));
    if (active) scheduledWorkflowOwnerArchived_ = active->data(0, Qt::UserRole + 3).toBool();
    else if (changed) scheduledWorkflowOwnerArchived_ = false;
    if (changed || scheduledWorkflowOwnerArchived_) dismissScheduledWorkflows();
    if (changed) {
        dismissWorkspaceSearchArtifact();
        dismissWorkspaceReadArtifact();
        closeHistoryImage();
        closeDelegatedReview();
        closeDeliverables();
        closeConversationStatistics();
        updateDelegatedReviewActions();
        updateDeliverables();
        updateHistoryImageActions();
        if (goalDialog_) goalDialog_->close();
        reviewTurn_->setChecked(false);
        reviewPane_->hide();
        retireContextSummary();
        ++scrollRevision_;
        navigation_->resetConversation();
        pressedApproval_.clear();
        approvalRetainReadArtifact_->setChecked(false);
        upload_->setDown(false);
        composerMenu_->cancelDirectoryLookup();
        {
            const QSignalBlocker inputBlocker(prompt_);
            prompt_->setPlainText(drafts_.value(activeId_).text);
        }
        updateDirectoryDraftHighlights();
        showStatus({});
        followEndAfterLayout();
    }
    updateDelegatedReviewParentTitle();
    updateControls();
}

void WorkbenchView::setTranscript(const QVector<Message>& messages, const QString& draft)
{
    const bool switched = transcriptSession_ != activeId_;
    transcriptSession_ = activeId_;
    if (switched || !sameTranscript(messages_, messages)) {
        messages_ = messages;
        if (reportPreview_ && !reportPreviewCurrent()) closeReportPreview();
        delegatedReviewsMenu_->close();
        if (pendingDelegatedReview_ && !delegatedReviewCurrent(pendingDelegatedReview_->conversation, pendingDelegatedReview_->run,
                                                               pendingDelegatedReview_->childId, pendingDelegatedReview_->teamRole))
            pendingDelegatedReview_.reset();
        if (delegatedReview_ && !delegatedReviewCurrent(delegatedReview_->conversation, delegatedReview_->run,
                                                       delegatedReview_->childId, delegatedReview_->teamRole))
            closeDelegatedReview();
        if (historyImage_ && !historyImageCurrent(historyImage_->conversation, historyImage_->run, historyImage_->name))
            closeHistoryImage();
        if (workspaceReadArtifactPreview_ &&
            !workspaceReadArtifactCurrent(workspaceReadArtifactPreview_->conversation, workspaceReadArtifactPreview_->run))
            dismissWorkspaceReadArtifact();
        const auto draft = drafts_.constFind(activeId_);
        if (!historyLoading_ && draft != drafts_.cend() &&
            ((draft->historyImage && !historyImageCurrent(activeId_, draft->historyImage->run, draft->historyImage->name)) ||
             (draft->readArtifact && !workspaceReadArtifactCurrent(activeId_, draft->readArtifact->source.run)))) {
            clearComposerAttachment(activeId_);
            updateControls();
        }
        validateContextSummarySource();
        renderMessages();
        updateDelegatedReviewActions();
        updateDeliverables();
        updateHistoryImageActions();
        updateWorkspaceReadArtifactActions();
        composerMenu_->refreshIfOpen();
    }
    setStreamingDraft(draft);
    updateWorkflowControls();
}

void WorkbenchView::setStreamingDraft(const QString& draft)
{
    auto* bar = scroll_->verticalScrollBar();
    const bool follow = bar->maximum() - bar->value() <= 16;
    emptyMessage_->setVisible(messages_.isEmpty() && draft.isEmpty());
    draftReply_->setText(draft);
    draftReply_->setVisible(!draft.isEmpty());
    if (follow && !navigation_->holdingPosition()) followEndAfterLayout();
}

void WorkbenchView::followEndAfterLayout()
{
    if (delegatedReviewPage_) return;
    auto* bar = scroll_->verticalScrollBar();
    const int initial = bar->value();
    QTimer::singleShot(0, this, [this, bar, initial, revision = scrollRevision_] {
        if (revision == scrollRevision_ && bar->value() == qMin(initial, bar->maximum()) && !navigation_->holdingPosition())
            bar->setValue(bar->maximum());
    });
}

void WorkbenchView::setRunState(bool running, bool stopping)
{
    running_ = running;
    stopping_ = running && stopping;
    updateControls();
}

void WorkbenchView::setHistoryRequired(bool required, bool canChoose)
{
    const bool changed = historyRequired_ != required;
    if (required) {
        setPlanReview(std::nullopt);
        setUserQuestion(std::nullopt);
        questionCard_->clearDrafts();
        closeReportPreview();
        dismissWorkspaceSearchArtifact();
        dismissWorkspaceReadArtifact();
        dismissScheduledWorkflows();
        closeWorkflowSchedules();
        closeWorkflowForm();
        workflowFormDrafts_.clear();
        closeHistoryImage();
        const auto origins = drafts_.keys();
        for (const auto& origin : origins)
            if (drafts_.value(origin).historyAttachment() != HistoryAttachment::None) clearComposerAttachment(origin);
        setTeamProgress(activeId_, teamProgressRun_, {});
        closeDelegatedReview();
        closeDeliverables();
    }
    historyRequired_ = required;
    historyChoiceAllowed_ = canChoose;
    if (changed) updateDirectoryCompletionAvailability();
    if (required) closeConversationStatistics();
    updateDelegatedReviewActions();
    if (changed) updateDeliverables();
    if (changed) updateHistoryImageActions();
    if (changed) updateWorkspaceReadArtifactActions();
    updateControls();
}

void WorkbenchView::setModelSettings(const ModelSettings& settings)
{
    const bool routeChanged = modelSettings_.provider != settings.provider
        || modelSettings_.endpoint != settings.endpoint || modelSettings_.model != settings.model;
    const bool imageCapabilityChanged = modelSettings_.imageInputEnabled != settings.imageInputEnabled;
    const bool compactionChanged = modelSettings_.autoCompactContext != settings.autoCompactContext;
    modelSettings_ = settings;
    if (routeChanged) {
        retireContextSummary();
        retireScheduledWorkflowReview();
        closeWorkflowForm();
    }
    if (routeChanged || imageCapabilityChanged || compactionChanged) {
        upload_->setDown(false);
        QVector<QPair<QString, HistoryAttachment>> revoked;
        for (auto it = drafts_.begin(); it != drafts_.end(); ++it) {
            if (it->upload && (routeChanged || compactionChanged || !it->imagePath.isEmpty() || it->historyImage)) {
                it->upload = false;
                ++it->revision;
                if (it->historyAttachment() != HistoryAttachment::None) revoked.append({it.key(), it->historyAttachment()});
            }
        }
        for (const auto& item : revoked) notifyHistoryAttachmentApprovalRevoked(item.first, item.second);
        composerMenu_->refreshIfOpen();
    }
    const auto label = providerLabel(settings.provider);
    model_->setText(settings.model.isEmpty() || settings.provider == QStringLiteral("replay")
        ? label : tr("%1 · %2").arg(label, settings.model));
    model_->setToolTip(tr("模型与凭据设置"));
    updateControls();
}

void WorkbenchView::setAgentAvailable(bool available, const QString& reason)
{
    agentAvailable_ = available;
    if (!available) mode_->setCurrentIndex(0);
    mode_->setToolTip(available ? tr("选择直接问答或 Agent 模式")
        : (reason.isEmpty() ? tr("启用兼容的 Agent 与 Harness 后可使用增强执行") : reason));
    updateControls();
}

void WorkbenchView::setApproval(const Approval& approval)
{
    if (approval_.id != approval.id || approval_.title != approval.title || approval_.detail != approval.detail ||
        approval_.runId != approval.runId || approval_.canRetainReadArtifact != approval.canRetainReadArtifact) {
        pressedApproval_.clear();
        approvalRetainReadArtifact_->setChecked(false);
    }
    approval_ = approval;
    approvalTitle_->setText(approval.title);
    approvalDetail_->setText(approval.detail);
    approvalRetainReadArtifact_->setVisible(approval.canRetainReadArtifact && workspaceReadArtifactAvailable_ && !approval.id.isEmpty());
    approvalCard_->setVisible(!approval.id.isEmpty());
    updateControls();
}

bool WorkbenchView::planReviewScopeCurrent() const
{
    return planReview_ && historyImageScope_ && !historyRequired_ && !historyLoading_ &&
        !activeId_.isEmpty() && activeId_ == transcriptSession_ && activeId_ == planReview_->conversation &&
        historyImageScope_->conversation == activeId_ && historyImageScope_->workspace == planReview_->workspace &&
        historyImageScope_->archived == archivedSessions_->isChecked() &&
        (allWorkspaces_ || selectedWorkspace_ == planReview_->workspace);
}

bool WorkbenchView::userQuestionScopeCurrent(const loom_ai::ports::UserQuestionScope& scope) const
{
    return historyImageScope_ && !historyRequired_ && !historyLoading_ &&
        !activeId_.isEmpty() && activeId_ == transcriptSession_ && activeId_ == scope.conversationId &&
        historyImageScope_->conversation == activeId_ && historyImageScope_->workspace == scope.workspaceId &&
        historyImageScope_->archived == archivedSessions_->isChecked() &&
        (allWorkspaces_ || selectedWorkspace_ == scope.workspaceId);
}

void WorkbenchView::setUserQuestion(std::optional<UserQuestionView> current, QVector<UserQuestionView> earlier)
{
    using namespace loom_ai::ports;
    const auto valid = [this](const UserQuestionView& view) {
        return userQuestionScopeCurrent(view.batch.scope) && !view.digest.isEmpty() &&
            view.digest == userQuestionDigest(view.batch) &&
            (!view.submission || !userQuestionSubmissionDigest(view.batch, *view.submission).isEmpty());
    };
    if (current && !valid(*current)) current.reset();
    if (current && archivedSessions_->isChecked()) current->canAnswer = current->canCancel = false;
    QSet<QByteArray> seen;
    if (current) seen.insert(current->digest);
    earlier.erase(std::remove_if(earlier.begin(), earlier.end(), [&](const UserQuestionView& view) {
        if (seen.contains(view.digest) || !valid(view)) return true;
        seen.insert(view.digest);
        return false;
    }), earlier.end());
    for (auto& view : earlier) view.canAnswer = view.canCancel = false;
    questionCard_->setQuestions(std::move(current), std::move(earlier));
    composerFrame_->setVisible(!questionCard_->ownsComposer());
    updateControls();
}

void WorkbenchView::setPlanReview(std::optional<PlanReviewView> review)
{
    if (historyRequired_ || historyLoading_) review.reset();
    if (review == planReview_) {
        planReviewHost_->setVisible(planReviewScopeCurrent());
        return;
    }
    if (auto* old = planReviewPanel_.data()) {
        planReviewPanel_.clear();
        old->hide();
        old->setObjectName({});
        for (auto* child : old->findChildren<QWidget*>(QString{}, Qt::FindDirectChildrenOnly)) child->setObjectName({});
        planReviewHost_->layout()->removeWidget(old);
        old->deleteLater();
    }
    planReview_ = std::move(review);
    planReviewHost_->setVisible(planReviewScopeCurrent());
    if (!planReview_) return;

    using loom_ai::ports::PlanReviewChoice;
    const auto& snapshot = *planReview_;
    auto* panel = new QFrame(planReviewHost_);
    planReviewPanel_ = panel;
    panel->setObjectName(QStringLiteral("loomAiPlanReview"));
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(9, 6, 9, 6);
    auto* header = new QHBoxLayout;
    header->addWidget(plainLabel(tr("计划审核"), panel));
    QString status;
    switch (snapshot.state) {
    case PlanReviewViewState::Pending: status = tr("等待审核"); break;
    case PlanReviewViewState::Decided:
        status = snapshot.choice == PlanReviewChoice::Approve ? tr("已记录批准，等待确认") : tr("已记录拒绝，等待确认");
        break;
    case PlanReviewViewState::Approved: status = tr("计划已批准"); break;
    case PlanReviewViewState::Rejected: status = tr("计划已拒绝"); break;
    case PlanReviewViewState::Expired: status = tr("审核已失效"); break;
    }
    auto* state = plainLabel(status, panel);
    state->setObjectName(QStringLiteral("loomAiPlanReviewStatus"));
    header->addWidget(state);
    header->addStretch();
    layout->addLayout(header);

    QStringList lines;
    for (int i = 0; i < snapshot.steps.size(); ++i)
        lines.append(QString::number(i + 1) + QStringLiteral(". ") + snapshot.steps.at(i));
    auto* steps = new QPlainTextEdit(lines.join('\n'), panel);
    steps->setObjectName(QStringLiteral("loomAiPlanReviewSteps"));
    steps->setAccessibleName(tr("计划步骤"));
    steps->setReadOnly(true);
    steps->setMaximumHeight(110);
    layout->addWidget(steps);

    if (snapshot.state == PlanReviewViewState::Pending || snapshot.state == PlanReviewViewState::Decided) {
        auto* actions = new QHBoxLayout;
        actions->addStretch();
        const auto add = [&](const QString& title, const QString& name, PlanReviewChoice choice) {
            auto* button = new QPushButton(title, panel);
            button->setObjectName(name);
            button->setEnabled(snapshot.canDecide && !archivedSessions_->isChecked() && !snapshot.draftSha256.isEmpty());
            connect(button, &QPushButton::clicked, this, [this, button, panel, choice] {
                if (planReviewPanel_ != panel || !button->isVisible() || !button->isEnabled() ||
                    !planReviewScopeCurrent() || archivedSessions_->isChecked() || !planReview_->canDecide) return;
                const auto run = planReview_->runId;
                const auto digest = planReview_->draftSha256;
                emit planReviewDecisionRequested(run, digest, choice);
            });
            actions->addWidget(button);
        };
        if (snapshot.state == PlanReviewViewState::Pending) {
            add(tr("拒绝计划"), QStringLiteral("loomAiRejectPlanReview"), PlanReviewChoice::Reject);
            add(tr("批准计划"), QStringLiteral("loomAiApprovePlanReview"), PlanReviewChoice::Approve);
        } else if (snapshot.choice == PlanReviewChoice::Approve || snapshot.choice == PlanReviewChoice::Reject) {
            add(snapshot.choice == PlanReviewChoice::Approve ? tr("继续确认批准") : tr("继续确认拒绝"),
                QStringLiteral("loomAiContinuePlanReview"), snapshot.choice);
        }
        layout->addLayout(actions);
    }
    planReviewHost_->layout()->addWidget(panel);
    panel->show();
}

void WorkbenchView::setPresets(const QVector<PresetChoice>& choices, const QString& selectedId)
{
    routingSkills_.clear();
    for (const auto& choice : choices)
        if (loom_ai::ports::isSkillPreset(choice.id) && !loom_ai::ports::isWorkspaceSearchSkillPreset(choice.id))
            routingSkills_.append({choice.id, choice.label});
    // A session can be reopened with a different Agent version. Preserve an unavailable choice visibly.
    const bool missing = !selectedId.isEmpty() && !(choices.isEmpty() && selectedId == "materials") &&
        std::none_of(choices.cbegin(), choices.cend(), [&](const auto& p) { return p.id == selectedId; });
    const auto add = [this](const QString& label, const QString& id, bool available, bool acceptsMaterials) {
        preset_->addItem(label, id);
        preset_->setItemData(preset_->count() - 1, available, Qt::UserRole + 1);
        preset_->setItemData(preset_->count() - 1, acceptsMaterials, Qt::UserRole + 2);
        if (loom_ai::ports::isSkillPreset(id)) preset_->setItemData(preset_->count() - 1, id, Qt::ToolTipRole);
    };
    const QSignalBlocker block(preset_);
    bool same = !missing && choices.size() == preset_->count();
    for (int i = 0; same && i < choices.size(); ++i)
        same = choices[i].id == preset_->itemData(i).toString() && choices[i].label == preset_->itemText(i)
            && choices[i].acceptsMaterials == preset_->itemData(i, Qt::UserRole + 2).toBool();
    if (!same) {
        preset_->clear();
        for (const auto& choice : choices) add(choice.label, choice.id, true, choice.acceptsMaterials);
        if (missing) {
            if (choices.isEmpty()) add(tr("使用默认 Agent"), {}, true, true);
            const auto label = loom_ai::ports::isSkillPreset(selectedId) ? selectedId.section('#', 0, 0).mid(5) : selectedId;
            add(tr("预设不可用 · %1").arg(label), selectedId, false, false);
        }
    }
    int selected = preset_->findData(selectedId);
    if (selected < 0) {
        for (int i = 0; i < preset_->count(); ++i) {
            if (preset_->itemData(i) != "skill-routing" && !loom_ai::isSkillFamily(preset_->itemData(i).toString())) { selected = i; break; }
        }
    }
    preset_->setCurrentIndex(selected);
    composerMenu_->refreshIfOpen();
    updateControls();
}

void WorkbenchView::showStatus(const QString& text)
{
    status_->setText(text);
    status_->setVisible(!text.isEmpty());
}

void WorkbenchView::setHistoryLoading(bool loading)
{
    if (historyLoading_ == loading) return;
    if (loading) {
        setPlanReview(std::nullopt);
        setUserQuestion(std::nullopt);
        closeReportExportPicker();
        dismissWorkspaceSearchArtifact();
        dismissWorkspaceReadArtifact();
        closeHistoryImage();
        delegatedReviewsMenu_->close();
        if (pendingDelegatedReview_ && pendingDelegatedReview_->teamRole) pendingDelegatedReview_.reset();
    }
    historyLoading_ = loading;
    if (reportPreview_ && reportPreview_->dialog) {
        reportPreview_->dialog->findChild<QPushButton*>(QStringLiteral("loomAiExport"))->setEnabled(!loading);
        reportPreview_->dialog->findChild<QPushButton*>(QStringLiteral("loomAiExportPdf"))->setEnabled(!loading);
    }
    updateDirectoryCompletionAvailability();
    setConversationStatistics({}, {});
    updateDelegatedReviewActions();
    updateDeliverables();
    updateHistoryImageActions();
    updateWorkspaceReadArtifactActions();
    composerMenu_->refreshIfOpen();
    updateControls();
}

void WorkbenchView::buildConversationStatistics()
{
    statisticsDialog_ = new QDialog(this);
    statisticsDialog_->setObjectName(QStringLiteral("loomAiConversationStatisticsDialog"));
    statisticsDialog_->setWindowTitle(tr("会话统计"));
    statisticsDialog_->resize(340, 300);
    auto* layout = new QVBoxLayout(statisticsDialog_);
    auto* status = plainLabel({}, statisticsDialog_);
    status->setObjectName(QStringLiteral("loomAiStatisticsStatus"));
    status->hide();
    layout->addWidget(status);
    auto* form = new QFormLayout;
    const auto addMetric = [&](const QString& name, const char* objectName) {
        auto* value = plainLabel(tr("—"), statisticsDialog_);
        value->setObjectName(QString::fromLatin1(objectName));
        form->addRow(name, value);
    };
    addMetric(tr("任务数"), "loomAiStatisticsTasks");
    addMetric(tr("运行次数"), "loomAiStatisticsRuns");
    addMetric(tr("已完成运行"), "loomAiStatisticsCompletedRuns");
    addMetric(tr("已完成模型调用"), "loomAiStatisticsCalls");
    addMetric(tr("报告用量的调用"), "loomAiStatisticsReportedCalls");
    addMetric(tr("输入 Token"), "loomAiStatisticsInputTokens");
    addMetric(tr("输出 Token"), "loomAiStatisticsOutputTokens");
    addMetric(tr("总 Token"), "loomAiStatisticsTotalTokens");
    layout->addLayout(form);
    layout->addWidget(plainLabel(tr("任务和运行包含分支继承的记录。模型调用和 Token 只统计本会话发生的调用。"),
                                 statisticsDialog_));
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, statisticsDialog_);
    diagnosticsButton_ = actions->addButton(tr("查看诊断…"), QDialogButtonBox::ActionRole);
    diagnosticsButton_->setObjectName(QStringLiteral("loomAiOpenConversationDiagnostics"));
    diagnosticsButton_->setEnabled(false);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, statisticsDialog_, &QDialog::reject);
    connect(statisticsButton_, &QPushButton::clicked, statisticsDialog_, &QDialog::open);
    connect(diagnosticsButton_, &QPushButton::clicked, this, &WorkbenchView::openConversationDiagnostics);
    connect(statisticsDialog_, &QDialog::finished, this, &WorkbenchView::closeConversationDiagnostics);
}

void WorkbenchView::setConversationStatistics(const QString& conversation, const loom_ai::ConversationStatistics& statistics)
{
    if (!conversation.isEmpty() && conversation != activeId_) return;
    const bool hasSession = !historyRequired_ && !activeId_.isEmpty();
    const bool available = hasSession && !historyLoading_ && !conversation.isEmpty();
    statisticsButton_->setVisible(hasSession);
    statisticsButton_->setEnabled(available);
    diagnosticsButton_->setEnabled(available);
    if (!available) closeConversationDiagnostics();

    auto* status = statisticsDialog_->findChild<QLabel*>("loomAiStatisticsStatus");
    status->setText(historyLoading_ ? tr("正在加载会话统计…") : tr("会话统计暂不可用"));
    status->setVisible(!available);
    const auto setMetric = [this, available, &statistics](const char* objectName, qint64 value, bool tokenUsage = false) {
        auto* label = statisticsDialog_->findChild<QLabel*>(objectName);
        if (!available) label->setText(tr("—"));
        else if (tokenUsage && !statistics.usage.reportedCalls) label->setText(tr("未报告"));
        else label->setText(QString::number(value));
    };
    setMetric("loomAiStatisticsTasks", statistics.tasks);
    setMetric("loomAiStatisticsRuns", statistics.runs);
    setMetric("loomAiStatisticsCompletedRuns", statistics.completedRuns);
    setMetric("loomAiStatisticsCalls", statistics.usage.completedCalls);
    setMetric("loomAiStatisticsReportedCalls", statistics.usage.reportedCalls);
    setMetric("loomAiStatisticsInputTokens", statistics.usage.inputTokens, true);
    setMetric("loomAiStatisticsOutputTokens", statistics.usage.outputTokens, true);
    setMetric("loomAiStatisticsTotalTokens", statistics.usage.totalTokens, true);
}

void WorkbenchView::closeConversationStatistics()
{
    if (!statisticsDialog_) return;
    setConversationStatistics({}, {});
    if (statisticsDialog_->isVisible()) statisticsDialog_->reject();
}

void WorkbenchView::openConversationDiagnostics()
{
    if (!statisticsDialog_->isVisible() || !diagnosticsButton_->isEnabled()) return;
    if (diagnosticsDialog_) { diagnosticsDialog_->raise(); return; }
    auto* dialog = new ConversationDiagnosticsDialog(statisticsDialog_);
    diagnosticsDialog_ = dialog;
    const auto conversation = activeId_;
    const auto request = QUuid::createUuid().toString(QUuid::WithoutBraces);
    diagnosticsRequest_ = request;
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        dialog->setObjectName({});
        if (diagnosticsDialog_ != dialog) return;
        diagnosticsDialog_.clear();
        diagnosticsRequest_.clear();
    });
    dialog->open();
    emit conversationDiagnosticsRequested(conversation, request);
}

void WorkbenchView::closeConversationDiagnostics()
{
    if (diagnosticsDialog_) diagnosticsDialog_->reject();
}

void WorkbenchView::showConversationDiagnostics(const QString& conversation, const QString& request,
                                               const QJsonDocument& diagnostic, const QVector<QString>& codes)
{
    if (!diagnosticsDialog_ || !diagnosticsDialog_->isVisible() || !diagnosticsButton_->isEnabled()
        || conversation != activeId_ || request.isEmpty() || request != diagnosticsRequest_) return;
    diagnosticsRequest_.clear();
    diagnosticsDialog_->setDiagnostic(diagnostic, codes);
}

bool WorkbenchView::canSendImage() const
{
    return !(agentAvailable_ && mode_->currentData().toBool()) && modelSettings_.imageInputEnabled &&
        modelSettings_.provider == QStringLiteral("vllm") && !modelSettings_.model.isEmpty() &&
        loom_ai::isLocalModelEndpoint(QUrl(modelSettings_.endpoint, QUrl::StrictMode));
}

void WorkbenchView::updateControls()
{
    if (planReviewHost_) planReviewHost_->setVisible(planReviewScopeCurrent());
    const bool catalogReady = !historyRequired_ && !historyLoading_;
    sessionCatalogMode_->setEnabled(catalogReady);
    sessionOrderMode_->setEnabled(catalogReady);
    sessions_->setDragEnabled(catalogReady);
    updateScheduledWorkflowAction();
    const auto draft = drafts_.value(activeId_);
    const bool attached = draft.hasMaterial();
    const bool withImage = !draft.imagePath.isEmpty() || draft.historyImage;
    const bool imageAvailable = canSendImage();
    const bool imageScope = !draft.historyImage || (historyImageOwnerMatches(*draft.historyImage) &&
                            draft.historyImage->routeRevision == historyImageRouteRevision_);
    const bool readArtifactReady = !draft.readArtifact || workspaceReadArtifactReferenceCurrent(draft.readArtifact->source);
    const bool enhanced = agentAvailable_ && mode_->currentData().toBool();
    const bool onlyMessages = enhanced && preset_->count() && !preset_->currentData(Qt::UserRole + 2).toBool();
    const auto selectedPreset = preset_->currentData().toString();
    const bool teamText = enhanced && selectedPreset == "team-text";
    reviewScope_->setVisible(teamText || (enhanced && selectedPreset == "delegated-review"));
    reviewScope_->setText(teamText ? tr("并行审阅和摘要，仅发送本轮输入的文字") : tr("审阅范围：仅发送本轮输入的文字。"));
    const bool skill = enhanced && loom_ai::ports::isSkillPreset(selectedPreset) && preset_->currentData(Qt::UserRole + 1).toBool();
    const bool routing = enhanced && selectedPreset == "skill-routing";
    const bool workspaceSearch = enhanced && loom_ai::usesWorkspaceSearch(selectedPreset);
    const bool searchSkill = enhanced && loom_ai::ports::isWorkspaceSearchSkillPreset(selectedPreset);
    const auto directory = selectedFileDirectory(workspaceSearchRoot_);
    workspaceSearchScope_->setVisible(workspaceSearch);
    workspaceSearchScope_->setEnabled(!running_ && !historyLoading_ && !workspaceSearchRoot_.workspaceId.isEmpty());
    workspaceSearchScope_->setItemText(1, directory.isEmpty() ? tr("请先在文件树中选定子目录") : tr("检索子目录 · %1").arg(directory));
    const bool searchReady = !workspaceSearch || (!workspaceSearchRoot_.workspaceId.isEmpty() &&
        modelSettings_.provider == QStringLiteral("vllm") && (!searchSkill || !workspaceSearchSkillGeneration_.isEmpty()) &&
        (workspaceSearchScope_->currentIndex() == 0 || !directory.isEmpty()));
    skillScope_->setVisible(skill || routing);
    if (routing) {
        const bool advertised = preset_->currentData(Qt::UserRole + 1).toBool() && !routingSkills_.isEmpty();
        const auto message = advertised ? tr("仅发送本轮文字和 %1 项技能的名称、版本、标题。本机模型可直接回答或选择一个技能。").arg(routingSkills_.size())
                                        : tr("自动选择技能当前不可用。可以保留草稿或切换到直接问答。");
        skillScope_->setText(message);
        QStringList entries;
        for (const auto& item : routingSkills_) entries.append(loom_ai::ports::skillRouteName(item.id) + " · " + item.label);
        skillScope_->setToolTip(entries.join('\n'));
        skillScope_->setAccessibleDescription(entries.join('\n'));
    } else if (skill) {
        skillScope_->setText(searchSkill ? tr("技能 %1 · 发送本轮文字，检索须另行批准").arg(preset_->currentText()) :
                                          tr("技能 %1 · 仅发送本轮输入的文字").arg(preset_->currentText()));
        skillScope_->setToolTip(selectedPreset);
        skillScope_->setAccessibleDescription(selectedPreset);
    }
    const bool remoteUpload = withImage ? imageAvailable && imageScope
        : attached && readArtifactReady && !onlyMessages && modelSettings_.provider == QStringLiteral("vllm");
    QString tooltip = withImage ? draft.imagePath : draft.materialPath;
    QString name = QFileInfo(tooltip).fileName();
    if (draft.historyImage) {
        name = tr("历史图片 · %1").arg(draft.historyImage->name);
        tooltip = draft.historyImage->name;
    } else if (draft.readArtifact) {
        name = tr("工具原文节录 · %1 · “%2”").arg(draft.readArtifact->source.name, draft.readArtifactPreview);
        tooltip = draft.readArtifact->source.name.toHtmlEscaped();
    } else if (!draft.excerpt.runId.isEmpty()) {
        name = tr("公开回答 %1 · “%2”").arg(draft.excerpt.runId.left(8), draft.excerptPreview);
        tooltip = draft.excerpt.materialName();
    } else if (!draft.file.digest.isEmpty()) {
        name = draft.file.relative;
        tooltip = QDir(draft.file.root.path).filePath(draft.file.relative);
    }
    if (withImage && !imageAvailable)
        name = tr("%1 · 图片需要启用支持图片的本机 vLLM 直接问答").arg(name);
    else if (!imageScope)
        name = tr("%1 · 图片来源已失效").arg(name);
    else if (!readArtifactReady)
        name = tr("%1 · 节录需要有效的原文和本机模型直接问答").arg(name);
    else if (!withImage && onlyMessages && attached)
        name = tr("%1 · 本轮只发送消息，资料留在草稿中").arg(name);
    material_->setText(name);
    material_->setToolTip(tooltip);
    material_->setVisible(attached);
    removeMaterial_->setVisible(attached);
    {
        const QSignalBlocker blocker(upload_);
        upload_->setChecked(remoteUpload && draft.upload);
    }
    upload_->setVisible(remoteUpload);
    const auto pending = submissions_.constFind(activeId_);
    const bool budgetPending = pending != submissions_.cend() && pending->lockAttachmentApproval;
    upload_->setEnabled(!budgetPending || ((pending->historyImage || pending->readArtifact) &&
                                         draft.historyAttachment() != HistoryAttachment::None));
    auto uploadScope = withImage ? tr("允许仅在本轮将图片发送至 %1（%2）").arg(modelSettings_.model, modelSettings_.endpoint)
        : draft.readArtifact ? tr("允许仅在本轮将选中的节录发送至 %1（%2）").arg(modelSettings_.model, modelSettings_.endpoint)
        : tr("允许本轮将所选资料发送至本机模型 %1").arg(modelSettings_.endpoint);
    if (!enhanced && modelSettings_.autoCompactContext) uploadScope += tr("，含同一服务的 /tokenize 计量");
    upload_->setText(uploadScope);
    const auto emptyText = historyRequired_ ? (historyLoading_ ? tr("正在打开任务历史…") : tr("打开任务历史后开始会话"))
                                           : tr("在下方输入第一条消息");
    if (emptyMessage_->text() != emptyText) emptyMessage_->setText(emptyText);
    openHistory_->setVisible(historyRequired_ || historyChoiceAllowed_);
    openHistory_->setEnabled(!historyLoading_ && !running_);
    openHistory_->setText(historyRequired_ ? tr("打开任务历史…") : tr("选择其他任务历史…"));
    newSession_->setEnabled(!historyRequired_);
    workspaceSelector_->setEnabled(!historyRequired_);
    workspaceActions_->setEnabled(!historyRequired_);
    historySearch_->setEnabled(!historyRequired_);
    prompt_->setEnabled(!historyRequired_);
    addMaterial_->setEnabled(!historyRequired_);
    addImage_->setVisible(imageAvailable);
    addImage_->setEnabled(!historyRequired_ && !historyLoading_ && !running_);
    if (historyImageUse_)
        historyImageUse_->setEnabled(historyImage_ && historyImage_->reference && canUseHistoryImage(*historyImage_->reference));
    updateWorkspaceReadArtifactSelection();
    reviewTurn_->setVisible(!searchSkill && !reviewRoot_.workspace.isEmpty());
    reviewTurn_->setEnabled(!teamText && !running_ && !historyLoading_ && !historyRequired_);
    mode_->setEnabled(agentAvailable_ && !running_ && !historyRequired_);
    preset_->setVisible(enhanced && preset_->count() > 0);
    preset_->setEnabled(!running_ && !historyRequired_);
    const bool presetReady = !enhanced || !preset_->count() || preset_->currentData(Qt::UserRole + 1).toBool();
    send_->setVisible(!running_);
    send_->setEnabled(presetReady && searchReady && (!routing || !routingSkills_.isEmpty()) && !running_ && !historyLoading_ && !historyRequired_ && approval_.id.isEmpty()
        && !questionCard_->ownsComposer()
        && !budgetPending && !draft.text.trimmed().isEmpty() && (!withImage || (imageAvailable && imageScope)) &&
        readArtifactReady && (!remoteUpload || draft.upload));
    stop_->setVisible(running_);
    stop_->setEnabled(running_ && !stopping_);
    stop_->setText(stopping_ ? tr("正在停止…") : tr("停止"));
    updateWorkflowControls();
}

void WorkbenchView::clearComposerAttachment(const QString& origin)
{
    auto& draft = drafts_[origin];
    const auto attachment = draft.historyAttachment();
    draft.clearAttachment();
    ++draft.revision;
    notifyHistoryAttachmentApprovalRevoked(origin, attachment);
}

void WorkbenchView::revokeHistoryAttachmentApproval(const QString& origin)
{
    auto draft = drafts_.find(origin);
    if (draft == drafts_.end() || !draft->upload || draft->historyAttachment() == HistoryAttachment::None) return;
    draft->upload = false;
    ++draft->revision;
    notifyHistoryAttachmentApprovalRevoked(origin, draft->historyAttachment());
}

void WorkbenchView::notifyHistoryAttachmentApprovalRevoked(const QString& origin, HistoryAttachment attachment)
{
    if (attachment == HistoryAttachment::None) return;
    auto submitted = submissions_.find(origin);
    if (submitted != submissions_.end() &&
        (attachment == HistoryAttachment::Image ? bool(submitted->historyImage) : bool(submitted->readArtifact)))
        submitted->historyAttachmentApprovalRevoked = true;
    if (attachment == HistoryAttachment::Image) emit historyImageApprovalRevoked(origin);
    else emit workspaceReadArtifactApprovalRevoked(origin);
}

void WorkbenchView::chooseMaterial()
{
    auto* chooser = new QFileDialog(this, tr("选择资料"));
    chooser->setAttribute(Qt::WA_DeleteOnClose);
    chooser->setFileMode(QFileDialog::ExistingFile);
    chooser->setNameFilter(tr("文本与 Markdown (*.txt *.md *.markdown)"));
    const auto session = activeId_;
    connect(chooser, &QFileDialog::fileSelected, this, [this, session](const QString& path) {
        clearComposerAttachment(session);
        drafts_[session].materialPath = path;
        updateControls();
    });
    chooser->open();
}

void WorkbenchView::chooseImage()
{
    if (!addImage_->isEnabled() || !canSendImage()) return;
    auto* chooser = new QFileDialog(this, tr("选择图片"));
    chooser->setObjectName(QStringLiteral("loomAiImagePicker"));
    chooser->setAttribute(Qt::WA_DeleteOnClose);
    chooser->setFileMode(QFileDialog::ExistingFile);
    chooser->setNameFilter(tr("图片 (*.png *.jpg *.jpeg)"));
    connect(chooser, &QFileDialog::fileSelected, this, [this, session = activeId_](const QString& path) {
        if (session != activeId_ || !addImage_->isEnabled() || !canSendImage() || path.isEmpty()) return;
        QFile source(path);
        const auto bytes = QFileInfo(source).isFile() && source.open(QIODevice::ReadOnly)
            ? source.read(loom_ai::maxModelImageBytes + 1) : QByteArray{};
        if (bytes.isEmpty() || bytes.size() > loom_ai::maxModelImageBytes || source.error() != QFileDevice::NoError) {
            auto& draft = drafts_[session];
            if (draft.historyAttachment() != HistoryAttachment::None) revokeHistoryAttachmentApproval(session);
            else {
                draft.upload = false;
                ++draft.revision;
            }
            showStatus(tr("无法读取图片，或图片超过 4 MiB。"));
            updateControls();
            return;
        }
        clearComposerAttachment(session);
        auto& draft = drafts_[session];
        draft.imagePath = path;
        draft.imageSha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        updateControls();
    });
    chooser->open();
}

void WorkbenchView::chooseExcerpt(const Message& answer)
{
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("loomAiExcerptPicker");
    dialog->setWindowTitle(tr("从公开回答中选取节录"));
    dialog->resize(620, 380);
    auto* box = new QVBoxLayout(dialog);
    box->addWidget(plainLabel(tr("%1 · 回答 %2").arg(title_->text(), answer.runId), dialog));
    auto* text = new QPlainTextEdit(HistoryExcerpt::displayText(answer.text), dialog);
    text->setObjectName("loomAiExcerptText");
    text->setReadOnly(true);
    box->addWidget(text);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* use = actions->addButton(tr("引用选中文字"), QDialogButtonBox::AcceptRole);
    use->setObjectName("loomAiUseExcerpt");
    use->setEnabled(false);
    connect(text, &QPlainTextEdit::copyAvailable, use, &QPushButton::setEnabled);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(actions, &QDialogButtonBox::accepted, dialog, [this, dialog, text, session = activeId_, id = answer.runId] {
        const auto cursor = text->textCursor();
        if (!cursor.hasSelection()) return;
        clearComposerAttachment(session);
        auto& draft = drafts_[session];
        draft.excerpt = {id, cursor.selectionStart(), cursor.selectionEnd() - cursor.selectionStart()};
        draft.excerptPreview = cursor.selectedText().left(80).simplified();
        updateControls();
        dialog->accept();
    });
    box->addWidget(actions);
    dialog->open();
}

void WorkbenchView::setRemindersVisible(bool value) { remindersButton_->setVisible(value); }

void WorkbenchView::appendReminderDraft(const QString& session, const QString& text)
{
    if (session.isEmpty() || activeId_ != session || text.isEmpty()) return;
    auto cursor = prompt_->textCursor();
    cursor.movePosition(QTextCursor::End);
    if (!prompt_->toPlainText().isEmpty()) cursor.insertText("\n");
    cursor.insertText(text);
    prompt_->setTextCursor(cursor);
    prompt_->setFocus();
}

void WorkbenchView::setFileScope(const QString& workspace, const files::WorkspaceRoot& root, bool available)
{
    browseFiles_->setVisible(!workspace.isEmpty() && (available || !root.identity.isEmpty()));
    if (fileScope_.workspaceId == workspace && fileScope_.root.path == root.path &&
        fileScope_.root.identity == root.identity && fileScope_.available == available) return;
    dismissWorkspaceSearchArtifact();
    fileScope_ = {workspace, root, available, fileScope_.revision + 1};
    updateDirectoryCompletionAvailability();
    contributedDirectory_.clear();
    if (!contributedBrowser_) fileBrowser_->setScope(workspace, root, available);
    else if (!contributedBrowserLifetime_.isCancellationRequested()) {
        contributedBrowser_->setScope(fileScope_);
        if (workspace.isEmpty()) contributedBrowser_->widget().hide();
    }
    updateControls();
}

void WorkbenchView::setReviewScope(WorkspaceReviewScope scope)
{
    if (!(reviewRoot_ == scope)) reviewTurn_->setChecked(false);
    reviewRoot_ = std::move(scope);
    reviewTurn_->setToolTip(tr("在发送前和回答结束时比较目录 %1 下可读取的文本文件。差异只在本地显示。").arg(reviewRoot_.root.path));
    updateControls();
}
void WorkbenchView::setWorkspaceSearchScope(loom_ai::ports::WorkspaceSearchScope scope, QString skillGeneration)
{
    if (loom_ai::ports::workspaceSearchScopeDigest(workspaceSearchRoot_) != loom_ai::ports::workspaceSearchScopeDigest(scope)) {
        dismissWorkspaceSearchArtifact();
        const QSignalBlocker block(workspaceSearchScope_);
        workspaceSearchScope_->setCurrentIndex(0);
    }
    workspaceSearchRoot_ = std::move(scope);
    workspaceSearchSkillGeneration_ = std::move(skillGeneration);
    updateControls();
}
bool WorkbenchView::workspaceSearchRecordCurrent(const QString& conversation, const WorkspaceSearchRecord& record) const
{
    auto scope = workspaceSearchRoot_;
    scope.relativeDirectory = record.directory;
    return conversation == activeId_ && !historyRequired_ && !historyLoading_ && fileScope_.available &&
        scope.workspaceId == record.workspaceId && fileScope_.workspaceId == scope.workspaceId &&
        fileScope_.root.identity == scope.root.identity && fileScope_.root.path == scope.root.path &&
        loom_ai::ports::workspaceSearchScopeDigest(scope) == record.scopeSha256;
}

void WorkbenchView::showWorkspaceSearchArtifact(const QString& conversation, const QString& metadata,
    const std::optional<loom_ai::ports::WorkspaceSearchArtifact>& artifact)
{
    if (conversation != activeId_ || historyRequired_ || historyLoading_) return;
    auto record = decodeWorkspaceSearchRecord(metadata);
    if (!record) return;
    if (artifact && workspaceSearchRecordCurrent(conversation, *record)) applyWorkspaceSearchArtifact(*record, *artifact);
    dismissWorkspaceSearchArtifact();
    workspaceSearchResults_ = showWorkspaceSearchRecord(this, std::move(*record),
        [this, conversation](const WorkspaceSearchRecord& result, const WorkspaceSearchHit& hit) {
            if (!workspaceSearchRecordCurrent(conversation, result)) {
                showStatus(tr("原工作区目录已变化，请重新检索"));
                return;
            }
            openFileHit(hit, result.query);
        });
}

void WorkbenchView::dismissWorkspaceSearchArtifact()
{
    auto dialog = workspaceSearchResults_;
    workspaceSearchResults_.clear();
    if (dialog) dialog->close();
}

loom_ai::ports::WorkspaceSearchScope WorkbenchView::submittedSearch(const QString& session, const QString& submission) const
{
    const auto it = submissions_.constFind(session);
    return it != submissions_.cend() && it->id == submission ? it->search : loom_ai::ports::WorkspaceSearchScope{};
}

QString WorkbenchView::submittedSearchSkillGeneration(const QString& session, const QString& submission) const
{
    const auto it = submissions_.constFind(session);
    return it != submissions_.cend() && it->id == submission ? it->searchSkillGeneration : QString{};
}
WorkspaceReviewScope WorkbenchView::submittedReview(const QString& session, const QString& token) const
{
    const auto it = submissions_.constFind(session);
    return it != submissions_.cend() && it->id == token ? it->review : WorkspaceReviewScope{};
}
QVector<loom_ai::ports::AgentPreset> WorkbenchView::submittedSkills(const QString& session, const QString& submission) const
{
    const auto it = submissions_.constFind(session);
    return it != submissions_.cend() && it->id == submission ? it->skills : QVector<loom_ai::ports::AgentPreset>{};
}
void WorkbenchView::openWorkspaceReview(const QString& metadata, std::shared_ptr<const ReviewReport> report)
{
    hideFiles();
    reviewPane_->present(metadata, std::move(report));
}

WorkspaceFileDraft WorkbenchView::submittedFile(const QString& session, const QString& token) const
{
    const auto it = submissions_.constFind(session);
    return it != submissions_.cend() && it->id == token ? it->file : WorkspaceFileDraft{};
}

HistoryExcerpt WorkbenchView::submittedExcerpt(const QString& originSession, const QString& submissionId) const
{
    const auto it = submissions_.constFind(originSession);
    return it != submissions_.cend() && it->id == submissionId ? it->excerpt : HistoryExcerpt{};
}

std::optional<HistoryImageReference> WorkbenchView::submittedHistoryImage(const QString& origin, const QString& submissionId) const
{
    const auto it = submissions_.constFind(origin);
    return it != submissions_.cend() && it->id == submissionId ? it->historyImage : std::nullopt;
}

bool WorkbenchView::historyImageApprovalCurrent(const QString& origin, const QString& submissionId) const
{
    const auto submitted = submissions_.constFind(origin);
    const auto draft = drafts_.constFind(origin);
    if (origin != activeId_ || submitted == submissions_.cend() || submitted->id != submissionId ||
        submitted->historyAttachmentApprovalRevoked || !submitted->historyImage || draft == drafts_.cend() ||
        !draft->historyImage || !draft->upload || draft->historyAttachmentChosenAt != submitted->historyAttachmentChosenAt) return false;
    const auto& reference = *submitted->historyImage;
    return reference == *draft->historyImage && reference.routeRevision == historyImageRouteRevision_ && canSendImage() &&
        !delegatedReviewPage_ && historyImageOwnerMatches(reference) && historyImageCurrent(origin, reference.run, reference.name);
}

void WorkbenchView::submit()
{
    if (historyLoading_ || delegatedReviewPage_ || !send_->isEnabled()) return;
    const auto draft = drafts_.value(activeId_);
    if (draft.historyImage && (!draft.upload || !canUseHistoryImage(*draft.historyImage))) return;
    if (draft.readArtifact && (!draft.upload || !canUseWorkspaceReadArtifact(draft.readArtifact->source))) return;
    if (draft.text.trimmed() == QStringLiteral("/goal")) {
        if (goalState_.visible) openGoal();
        else showStatus(tr("启用支持目标执行的 Agent 后可以创建会话目标"));
        return;
    }
    const auto token = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const bool enhanced = agentAvailable_ && mode_->currentData().toBool();
    const bool onlyMessages = enhanced && preset_->count() && !preset_->currentData(Qt::UserRole + 2).toBool();
    const bool teamText = enhanced && preset_->currentData() == "team-text";
    const auto selectedPreset = preset_->currentData().toString();
    const bool searchSkill = enhanced && loom_ai::ports::isWorkspaceSearchSkillPreset(selectedPreset);
    auto search = enhanced && loom_ai::usesWorkspaceSearch(selectedPreset) ? workspaceSearchRoot_ : loom_ai::ports::WorkspaceSearchScope{};
    if (!search.workspaceId.isEmpty() && workspaceSearchScope_->currentIndex() == 1)
        search.relativeDirectory = selectedFileDirectory(search);
    QVector<WorkspaceDirectoryReference> directories;
    if (!searchSkill) {
        directories.reserve(draft.directories.size());
        for (const auto& mention : draft.directories) directories.append(mention.reference);
    }
    const bool historyAttachment = draft.historyAttachment() != HistoryAttachment::None;
    submissions_.insert(activeId_, {token, draft.revision, !historyAttachment && onlyMessages && draft.hasMaterial(),
                                    onlyMessages ? HistoryExcerpt{} : draft.excerpt, onlyMessages ? WorkspaceFileDraft{} : draft.file,
                                    !teamText && !searchSkill && reviewTurn_->isChecked() ? reviewRoot_ : WorkspaceReviewScope{},
                                    enhanced && preset_->currentData() == "skill-routing" ? routingSkills_ : QVector<loom_ai::ports::AgentPreset>{},
                                    std::move(search), historyAttachment || (!enhanced && modelSettings_.autoCompactContext && draft.hasMaterial()),
                                    std::move(directories), draft.historyImage, draft.readArtifact, draft.historyAttachmentChosenAt,
                                    false, searchSkill ? workspaceSearchSkillGeneration_ : QString{}});
    updateControls();
    if (draft.readArtifact) {
        emit workspaceReadArtifactSendRequested(draft.text.trimmed(), draft.upload, token);
        return;
    }
    if (draft.historyImage) {
        emit historyImageSendRequested(draft.text.trimmed(), draft.upload, token);
        return;
    }
    if (!draft.imagePath.isEmpty()) {
        emit imageSendRequested(draft.text.trimmed(), draft.imagePath, draft.upload, token, draft.imageSha256);
        return;
    }
    const bool remoteUpload = !onlyMessages && modelSettings_.provider == QStringLiteral("vllm")
        && draft.hasMaterial() && draft.upload;
    emit sendRequested(draft.text.trimmed(), onlyMessages ? QString{} : draft.materialPath, remoteUpload, enhanced, token,
                       enhanced ? preset_->currentData().toString() : QString{});
}

void WorkbenchView::acceptSend(const QString& originSession, const QString& submissionId, const QString& admittedSession)
{
    const auto it = submissions_.find(originSession);
    if (it == submissions_.end() || it->id != submissionId) return;
    const auto revision = it->revision;
    const bool keptMaterial = it->keptMaterial;
    const auto attachmentChosenAt = it->historyAttachmentChosenAt;
    if (activeId_ == originSession && !it->review.workspace.isEmpty()) reviewTurn_->setChecked(false);
    submissions_.erase(it);
    if (drafts_.value(originSession).revision == revision) {
        if (keptMaterial) {
            auto& draft = drafts_[originSession];
            draft.text.clear();
            draft.directories.clear();
            draft.upload = false;
            ++draft.revision;
            if (originSession.isEmpty() && !admittedSession.isEmpty() && !drafts_.contains(admittedSession)) {
                const auto remaining = draft;
                drafts_.remove(originSession);
                drafts_.insert(admittedSession, remaining);
            }
        } else {
            drafts_.remove(originSession);
        }
        if (activeId_ == originSession) {
            const QSignalBlocker blocker(prompt_);
            prompt_->clear();
            updateDirectoryDraftHighlights();
        }
    } else if (attachmentChosenAt) {
        auto draft = drafts_.find(originSession);
        if (draft != drafts_.end() && draft->historyAttachmentChosenAt == attachmentChosenAt) {
            // The question draft may have changed while this one-turn reference was admitted.
            draft->clearAttachment();
            ++draft->revision;
        }
    }
    updateControls();
}

void WorkbenchView::renderMessages()
{
    workflowControls_.clear();
    teamProgressButtons_.clear();
    while (messagesLayout_->count() > 3) {
        auto* item = messagesLayout_->takeAt(1);
        delete item->widget();
        delete item;
    }
    QVector<TranscriptEntry> entries;
    for (const auto& message : messages_) {
        auto entry = addMessage(message, entries.size());
        if (entry.body) entries.append(std::move(entry));
    }
    navigation_->replaceEntries(std::move(entries));
}

void WorkbenchView::rejectSend(const QString& originSession, const QString& submissionId)
{
    const auto it = submissions_.find(originSession);
    if (it == submissions_.end() || it->id != submissionId) return;
    submissions_.erase(it);
    if (originSession == activeId_) updateControls();
}

TranscriptEntry WorkbenchView::addMessage(const Message& message, int index)
{
    TranscriptEntry entry;
    auto* row = new QFrame;
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(0, 0, 0, 0);
    auto* body = new QFrame(row);
    auto* parts = new QVBoxLayout(body);
    parts->setContentsMargins(8, 5, 8, 5);
    parts->setSpacing(5);
    if (message.workflow) {
        addWorkflowRun(*parts, message);
    } else if (message.kind == Message::Kind::User) {
        line->addStretch(1);
        body->setObjectName(QStringLiteral("loomAiUserBubble"));
        const auto metrics = body->fontMetrics();
        int width = metrics.horizontalAdvance(message.text.left(500));
        if (!message.imageName.isEmpty()) {
            const auto label = tr("图片 · %1").arg(message.imageName);
            auto* image = plainLabel(label, body);
            image->setObjectName(QStringLiteral("loomAiHistoryImage"));
            auto* attachment = new QHBoxLayout;
            attachment->addWidget(image, 1);
            int attachmentWidth = metrics.horizontalAdvance(label);
            if (!message.runId.isEmpty()) {
                auto* preview = new QPushButton(tr("预览图片"), body);
                preview->setObjectName(QStringLiteral("loomAiOpenHistoryImage"));
                preview->setAccessibleName(tr("预览图片 · %1").arg(message.imageName));
                connect(preview, &QPushButton::clicked, this, [this, conversation = activeId_, run = message.runId,
                        name = message.imageName] { requestHistoryImage(conversation, run, name); });
                attachment->addWidget(preview);
                attachmentWidth += preview->sizeHint().width() + qMax(0, attachment->spacing());
            }
            parts->addLayout(attachment);
            width = qMax(width, attachmentWidth);
        }
        body->setMaximumWidth(qBound(48, width + 24, 680));
        auto* text = plainLabel(message.text, body);
        parts->addWidget(text);
        entry = {QStringLiteral("question-") + (message.runId.isEmpty() ? QString::number(index) : message.runId), HistoryExcerpt::displayText(message.text), text, true};
    } else if (message.kind == Message::Kind::Assistant) {
        PlanChecklist* checklist = nullptr;
        bool displayedByChecklist = false;
        if (!message.runId.isEmpty() && !message.planSteps.isEmpty()) {
            QStringList generated;
            for (const auto& step : message.planSteps) generated.append("- [ ] " + step.text);
            displayedByChecklist = generated.join('\n') == message.text;
            checklist = new PlanChecklist(message.planSteps, [this, session = activeId_, run = message.runId](const QString& step, bool value) {
                if (session == activeId_) emit planStepCheckRequested(session, run, step, value);
            }, body);
        }
        if (displayedByChecklist) {
            entry = {message.runId, checklist->plainText(), checklist, false};
        } else {
            auto* text = new MarkdownView(message.text);
            parts->addWidget(text);
            if (!message.runId.isEmpty()) entry = {message.runId, text->toPlainText(), text, false};
        }
        if (checklist) parts->addWidget(checklist);
        auto* report = new QPushButton(tr("预览或导出 Markdown…"), body);
        report->setObjectName(QStringLiteral("loomAiReport"));
        connect(report, &QPushButton::clicked, this, [this, message, conversation = activeId_] {
            if (conversation == activeId_) showReport(message);
        });
        auto* actions = new QHBoxLayout;
        actions->addWidget(report);
        if (hasDelegatedReview(message)) {
            auto* review = new QPushButton(tr("打开子会话"), body);
            review->setObjectName(QStringLiteral("loomAiOpenDelegatedReview"));
            connect(review, &QPushButton::clicked, this, [this, review, conversation = activeId_, run = message.runId,
                    childId = message.delegatedReviewChildId] { requestDelegatedReview(conversation, run, childId, review); });
            actions->addWidget(review);
        }
        if (!message.runId.isEmpty()) {
            auto* branch = new QPushButton(tr("从此处分支"), body);
            branch->setObjectName("loomAiBranch");
            connect(branch, &QPushButton::clicked, this, [this, id = message.runId] { emit branchRequested(id); });
            actions->addWidget(branch);
        }
        actions->addStretch();
        parts->addLayout(actions);
    } else if (message.kind == Message::Kind::Tool) {
        auto* disclose = new QToolButton(body);
        disclose->setObjectName(QStringLiteral("loomAiToolProcess"));
        disclose->setText(message.text);
        disclose->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        disclose->setArrowType(Qt::RightArrow);
        disclose->setCheckable(true);
        disclose->setAutoRaise(true);
        auto* detail = plainLabel(message.detail, body);
        detail->hide();
        connect(disclose, &QToolButton::toggled, detail, &QLabel::setVisible);
        connect(disclose, &QToolButton::toggled, disclose, [disclose](bool open) {
            disclose->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        });
        parts->addWidget(disclose, 0, Qt::AlignLeft);
        parts->addWidget(detail);
    } else {
        auto* text = plainLabel(message.text, body);
        parts->addWidget(text);
        if (hasTeamResults(message)) entry = {message.runId, HistoryExcerpt::displayText(message.text), text, false};
        if (!message.retryTaskId.isEmpty()) {
            auto* retry = new QPushButton(tr("重试"), body);
            retry->setObjectName("loomAiRetry");
            connect(retry, &QPushButton::clicked, this, [this, id = message.retryTaskId] { emit retryRequested(id); });
            parts->addWidget(retry, 0, Qt::AlignLeft);
        }
    }
    if (hasTeamResults(message)) {
        auto* actions = new QHBoxLayout;
        for (const auto& result : message.teamResults) {
            const auto title = teamRoleTitle(result.role);
            auto* role = new QPushButton(title, body);
            role->setObjectName(QStringLiteral("loomAiOpenTeamResult"));
            if (message.kind == Message::Kind::User) {
                role->setProperty("teamRoleTitle", title);
                teamProgressButtons_.insert(result.childId, role);
                if (const auto* progress = teamRoleProgress(message.runId, result.childId))
                    role->setText(tr("%1 · %2").arg(title, teamProgressStatus(progress->status)));
            }
            connect(role, &QPushButton::clicked, this, [this, role, conversation = activeId_, run = message.runId, result] {
                requestDelegatedReview(conversation, run, result.childId, role, result.role);
            });
            actions->addWidget(role);
        }
        actions->addStretch();
        parts->addLayout(actions);
    }
    if (!message.workspaceReview.isEmpty()) {
        parts->addWidget(plainLabel(workspaceReviewSummary(message.workspaceReview), body));
        auto* review = new QPushButton(tr("审阅本轮文件变更"), body);
        review->setObjectName("loomAiOpenWorkspaceReview");
        connect(review, &QPushButton::clicked, this, [this, id = message.runId, conversation = activeId_] {
            if (activeId_ == conversation) emit workspaceReviewRequested(conversation, id);
        });
        parts->addWidget(review);
    }
    if (!message.workspaceSearch.isEmpty()) {
        auto* search = new QPushButton(tr("本轮工作区匹配"), body);
        search->setObjectName("loomAiOpenWorkspaceSearchResults");
        connect(search, &QPushButton::clicked, this, [this, metadata = message.workspaceSearch, conversation = activeId_,
                   run = message.runId, lookup = message.hasWorkspaceSearchArtifact || message.workspaceSearchRequiresLookup] {
            if (conversation != activeId_ || historyRequired_ || historyLoading_) return;
            if (lookup) emit workspaceSearchArtifactRequested(conversation, run);
            else showWorkspaceSearchArtifact(conversation, metadata, std::nullopt);
        });
        parts->addWidget(search);
    }
    if (message.kind == Message::Kind::Assistant && message.hasWorkspaceReadArtifact && !message.runId.isEmpty()) {
        auto* original = new QPushButton(tr("查看本地文件原文"), body);
        original->setObjectName(QStringLiteral("loomAiOpenWorkspaceReadArtifact"));
        connect(original, &QPushButton::clicked, this, [this, conversation = activeId_, run = message.runId] {
            requestWorkspaceReadArtifact(conversation, run);
        });
        parts->addWidget(original, 0, Qt::AlignLeft);
    }
    for (const auto& reference : message.references) {
        auto* button = new QPushButton(reference.label, body);
        button->setObjectName(QStringLiteral("loomAiReference"));
        connect(button, &QPushButton::clicked, this, [this, reference] { showReference(reference); });
        parts->addWidget(button, 0, Qt::AlignLeft);
    }
    line->addWidget(body, message.kind == Message::Kind::User ? 4 : 1);
    messagesLayout_->insertWidget(messagesLayout_->count() - 2, row);
    return entry;
}

bool WorkbenchView::delegatedReviewCurrent(const QString& conversation, const QString& run, const QString& childId,
                                           std::optional<loom_ai::ports::TeamTextRole> teamRole) const
{
    return !historyRequired_ && !conversation.isEmpty() &&
           activeId_ == conversation && transcriptSession_ == conversation &&
           std::any_of(messages_.cbegin(), messages_.cend(), [&](const Message& message) {
               if (message.runId != run) return false;
               if (!teamRole) return hasDelegatedReview(message) && message.delegatedReviewChildId == childId;
               return hasTeamResults(message) && message.teamResults.contains({childId, *teamRole});
           });
}

void WorkbenchView::updateDelegatedReviewActions()
{
    int count = 0;
    for (const auto& message : messages_) {
        if (hasDelegatedReview(message)) ++count;
        if (hasTeamResults(message)) count += int(message.teamResults.size());
    }
    const bool available = !historyRequired_ && !historyLoading_ && !activeId_.isEmpty() &&
        transcriptSession_ == activeId_ && count > 0;
    const auto label = tr("子会话（%1）").arg(count);
    delegatedReviewsButton_->setText(label);
    delegatedReviewsButton_->setVisible(available);
    if (delegatedReviewCatalogButton_) {
        delegatedReviewCatalogButton_->setText(label);
        delegatedReviewCatalogButton_->setEnabled(available);
    }
    for (auto* action : scroll_->findChildren<QPushButton*>(QStringLiteral("loomAiOpenDelegatedReview")))
        action->setEnabled(available);
    for (auto* action : scroll_->findChildren<QPushButton*>(QStringLiteral("loomAiOpenTeamResult")))
        action->setEnabled(available);
}

void WorkbenchView::updateDelegatedReviewParentTitle()
{
    if (!delegatedReviewParentButton_) return;
    const auto parentTitle = title_->text();
    auto visibleTitle = delegatedReviewParentButton_->fontMetrics().elidedText(parentTitle, Qt::ElideRight, 200);
    visibleTitle.replace('&', QStringLiteral("&&"));
    delegatedReviewParentButton_->setText(tr("← %1").arg(visibleTitle));
    delegatedReviewParentButton_->setAccessibleName(tr("返回父会话 · %1").arg(parentTitle));
    delegatedReviewParentButton_->setToolTip(tr("返回父会话 · %1").arg(parentTitle));
}

void WorkbenchView::openDelegatedReviewCatalog(QPushButton* anchor)
{
    if (historyLoading_ || !anchor->isVisible() || !anchor->isEnabled()) return;
    delegatedReviewsMenu_->clear();
    const auto append = [this, anchor](QString title, const QString& run, const QString& childId,
                                       std::optional<loom_ai::ports::TeamTextRole> teamRole = {}) {
        title = delegatedReviewsMenu_->fontMetrics().elidedText(title, Qt::ElideRight, 340);
        title.replace('&', QStringLiteral("&&"));
        auto* action = delegatedReviewsMenu_->addAction(title);
        if (delegatedReview_ && delegatedReview_->run == run && delegatedReview_->childId == childId &&
            delegatedReview_->teamRole == teamRole) {
            action->setCheckable(true);
            action->setChecked(true);
        }
        connect(action, &QAction::triggered, this, [this, conversation = activeId_, run, childId, teamRole,
                origin = QPointer<QPushButton>{anchor}] {
            if (origin && origin->isVisible()) requestDelegatedReview(conversation, run, childId, origin, teamRole);
        });
    };
    for (const auto& message : messages_) {
        if (hasDelegatedReview(message)) append(message.text.simplified(), message.runId, message.delegatedReviewChildId);
        if (!hasTeamResults(message)) continue;
        const auto parent = HistoryExcerpt::displayText(message.text).simplified();
        for (const auto& result : message.teamResults) {
            auto title = teamRoleTitle(result.role);
            if (message.kind == Message::Kind::User)
                if (const auto* progress = teamRoleProgress(message.runId, result.childId))
                    title = tr("%1 · %2").arg(title, teamProgressStatus(progress->status));
            append(tr("%1 · %2").arg(title, parent), message.runId, result.childId, result.role);
        }
    }
    if (!delegatedReviewsMenu_->isEmpty())
        delegatedReviewsMenu_->popup(anchor->mapToGlobal(QPoint(0, anchor->height())));
}

void WorkbenchView::requestDelegatedReview(const QString& conversation, const QString& run, const QString& childId,
                                            QWidget* origin, std::optional<loom_ai::ports::TeamTextRole> teamRole)
{
    if (historyLoading_ || !delegatedReviewCurrent(conversation, run, childId, teamRole)) return;
    delegatedReviewsMenu_->close();
    if (delegatedReview_ && delegatedReview_->run == run && delegatedReview_->childId == childId &&
        delegatedReview_->teamRole == teamRole) {
        pendingDelegatedReview_.reset();
        return;
    }
    closeReportPreview();
    const int parentScroll = delegatedReview_ ? delegatedReview_->parentScroll : scroll_->verticalScrollBar()->value();
    pendingDelegatedReview_ = DelegatedReviewSelection{conversation, run, childId,
        origin == delegatedReviewCatalogButton_ ? nullptr : origin, parentScroll, teamRole};
    emit delegatedReviewRequested(conversation, run, childId);
}

void WorkbenchView::closeDelegatedReview()
{
    delegatedReviewsMenu_->close();
    pendingDelegatedReview_.reset();
    delegatedReview_.reset();
    if (!delegatedReviewPage_) return;
    const auto page = delegatedReviewPage_;
    delegatedReviewPage_.clear();
    delegatedReviewParentButton_ = nullptr;
    delegatedReviewCatalogButton_ = nullptr;
    teamResultState_.reset();
    teamResultStatus_ = nullptr;
    teamResultMember_ = nullptr;
    teamResultError_ = nullptr;
    teamResultBody_ = nullptr;
    conversationStack_->setCurrentWidget(parentConversationPage_);
    retireDelegatedReviewPage(page);
}

void WorkbenchView::retireDelegatedReviewPage(QWidget* page)
{
    if (!page) return;
    closeReportPreview(page);
    page->hide();
    conversationStack_->removeWidget(page);
    page->setObjectName({});
    page->deleteLater();
}

void WorkbenchView::returnFromDelegatedReview()
{
    if (!delegatedReview_) return;
    const auto selection = *delegatedReview_;
    closeDelegatedReview();
    if (!delegatedReviewCurrent(selection.conversation, selection.run, selection.childId, selection.teamRole)) return;

    conversationStack_->layout()->activate();
    parentConversationPage_->layout()->activate();
    if (selection.origin && selection.origin->isVisible() && selection.origin->isEnabled()) selection.origin->setFocus();
    else if (delegatedReviewsButton_->isVisible()) delegatedReviewsButton_->setFocus();
    else prompt_->setFocus();
    scroll_->verticalScrollBar()->setValue(selection.parentScroll);
    if (!navigation_->scrollToEntry(selection.run, true) && selection.teamRole)
        navigation_->scrollToEntry(QStringLiteral("question-") + selection.run, true);
}

void WorkbenchView::showDelegatedReview(const QString& conversation, const QString& run, const QString& childId,
                                       const QString& prompt, const QString& report, const QString& model, bool copied)
{
    if (report.trimmed().isEmpty()) return;
    showChildSession(conversation, run, childId, prompt, report, model, copied, {});
}

void WorkbenchView::showTeamResult(const QString& conversation, const QString& run, const QString& childId,
                                  loom_ai::ports::TeamTextRole role, const QString& prompt, const QString& report,
                                  const QString& model, const QString& status, const QString& error)
{
    const auto title = teamResultStatus(status);
    const bool completed = status == QStringLiteral("completed");
    const bool hasReport = !report.trimmed().isEmpty();
    if (title.isEmpty() || completed != hasReport) {
        rejectTeamResult(conversation, run, childId);
        return;
    }
    const TeamResultState saved{role, title, teamResultError(error)};
    if (!historyLoading_ && delegatedReview_ && teamResultState_ && teamResultState_->status.isEmpty() &&
        delegatedReview_->conversation == conversation && delegatedReview_->run == run && delegatedReview_->childId == childId &&
        delegatedReview_->teamRole == role && delegatedReviewCurrent(conversation, run, childId, role)) {
        teamResultState_ = saved;
        teamResultError_->setText(saved.error);
        teamResultError_->setVisible(!saved.error.isEmpty());
        auto& body = *static_cast<QVBoxLayout*>(teamResultBody_->layout());
        while (auto* item = body.takeAt(0)) {
            delete item->widget();
            delete item;
        }
        addChildReport(teamResultBody_, body, report, run, true);
        updateTeamResultProgress();
        return;
    }
    showChildSession(conversation, run, childId, prompt, hasReport ? report : QString(), model, false,
                     saved);
}

std::optional<TeamResultSelection> WorkbenchView::selectedTeamResult() const
{
    if (!delegatedReview_ || !teamResultState_ ||
        !delegatedReviewCurrent(delegatedReview_->conversation, delegatedReview_->run, delegatedReview_->childId,
                                delegatedReview_->teamRole)) return {};
    return TeamResultSelection{delegatedReview_->run, delegatedReview_->childId, teamResultState_->role,
                               !teamResultState_->status.isEmpty()};
}

void WorkbenchView::showTeamProgress(const QString& conversation, const QString& run, const QString& childId,
                                    loom_ai::ports::TeamTextRole role, const QString& prompt, const QString& model)
{
    showChildSession(conversation, run, childId, prompt, {}, model, false, TeamResultState{role, {}, {}});
}

const TeamRoleProgress* WorkbenchView::teamRoleProgress(const QString& run, const QString& childId) const
{
    if (run != teamProgressRun_) return nullptr;
    const auto found = std::find_if(teamProgress_.cbegin(), teamProgress_.cend(), [&](const auto& role) {
        return role.childId == childId;
    });
    return found == teamProgress_.cend() ? nullptr : &*found;
}

void WorkbenchView::setTeamProgress(const QString& conversation, const QString& run, const QVector<TeamRoleProgress>& roles)
{
    if (conversation != activeId_ || transcriptSession_ != conversation || run.isEmpty()) return;
    if (roles.isEmpty()) {
        if (run != teamProgressRun_) return;
    } else {
        if (historyLoading_ || historyRequired_ || roles.size() != 2 || roles.front().childId == roles.back().childId ||
            !std::any_of(messages_.cbegin(), messages_.cend(), [&](const auto& message) {
                return message.runId == run && hasTeamResults(message) &&
                    std::all_of(roles.cbegin(), roles.cend(), [&](const auto& progress) {
                        return std::any_of(message.teamResults.cbegin(), message.teamResults.cend(), [&](const auto& link) {
                            return progress.childId == link.childId;
                        });
                    });
            })) return;
        if (run == teamProgressRun_ && roles == teamProgress_) return;
    }

    for (const auto& role : teamProgress_) {
        if (auto* button = teamProgressButtons_.value(role.childId)) button->setText(button->property("teamRoleTitle").toString());
    }
    teamProgressRun_ = roles.isEmpty() ? QString{} : run;
    teamProgress_ = roles;
    for (const auto& role : teamProgress_) {
        if (auto* button = teamProgressButtons_.value(role.childId))
            button->setText(tr("%1 · %2").arg(button->property("teamRoleTitle").toString(), teamProgressStatus(role.status)));
    }
    updateTeamResultProgress();
}

void WorkbenchView::updateTeamResultProgress()
{
    if (!delegatedReview_ || !teamResultState_) return;
    const auto* progress = teamRoleProgress(delegatedReview_->run, delegatedReview_->childId);
    auto status = teamResultState_->status;
    if (status.isEmpty()) status = progress ? teamProgressStatus(progress->status) : tr("进度暂不可用");
    teamResultStatus_->setText(tr("状态 · %1").arg(status));
    const auto member = progress ? progress->member : QString{};
    teamResultMember_->setText(tr("成员 · %1").arg(member));
    teamResultMember_->setVisible(!member.isEmpty());
}

void WorkbenchView::rejectTeamResult(const QString& conversation, const QString& run, const QString& childId)
{
    if (pendingDelegatedReview_ && pendingDelegatedReview_->teamRole &&
        pendingDelegatedReview_->conversation == conversation && pendingDelegatedReview_->run == run &&
        pendingDelegatedReview_->childId == childId) pendingDelegatedReview_.reset();
}

void WorkbenchView::showChildSession(const QString& conversation, const QString& run, const QString& childId,
                                     const QString& prompt, const QString& report, const QString& model, bool copied,
                                     const std::optional<TeamResultState>& team)
{
    std::optional<loom_ai::ports::TeamTextRole> teamRole;
    if (team) teamRole = team->role;
    if (historyLoading_ || !pendingDelegatedReview_ || pendingDelegatedReview_->conversation != conversation ||
        pendingDelegatedReview_->run != run || pendingDelegatedReview_->childId != childId || pendingDelegatedReview_->teamRole != teamRole ||
        !delegatedReviewCurrent(conversation, run, childId, teamRole) || prompt.trimmed().isEmpty()) return;

    closeReportPreview();
    const auto previous = delegatedReviewPage_;
    auto* page = new QWidget(conversationStack_);
    delegatedReviewPage_ = page;
    delegatedReview_ = std::move(pendingDelegatedReview_);
    pendingDelegatedReview_.reset();
    page->setObjectName(team ? QStringLiteral("loomAiTeamResult") : QStringLiteral("loomAiDelegatedReview"));
    page->setWindowTitle(team ? teamRoleTitle(team->role) : tr("委派文字审阅"));
    page->setAccessibleName(page->windowTitle());
    auto* box = new QVBoxLayout(page);
    box->setContentsMargins(24, 14, 24, 14);
    box->setSpacing(8);
    auto* header = new QHBoxLayout;
    auto* back = delegatedReviewParentButton_ = new QPushButton(page);
    back->setObjectName(QStringLiteral("loomAiReturnFromDelegatedReview"));
    updateDelegatedReviewParentTitle();
    header->addWidget(back);
    auto* heading = plainLabel(page->windowTitle(), page);
    heading->setObjectName(QStringLiteral("loomAiDelegatedReviewTitle"));
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    header->addWidget(heading, 1);
    auto* catalog = delegatedReviewCatalogButton_ = new QPushButton(page);
    catalog->setObjectName(QStringLiteral("loomAiChildSessionCatalogButton"));
    catalog->setToolTip(tr("查看同一父会话的其他子会话"));
    updateDelegatedReviewActions();
    header->addWidget(catalog);
    box->addLayout(header);
    connect(back, &QPushButton::clicked, this, &WorkbenchView::returnFromDelegatedReview);
    connect(catalog, &QPushButton::clicked, this, [this, catalog] { openDelegatedReviewCatalog(catalog); });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), page);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, this, &WorkbenchView::returnFromDelegatedReview);

    const auto displayedModel = model.isEmpty() ? tr("未记录") : model;
    const auto source = team ? tr("角色 · %1    模型 · %2").arg(teamRoleTitle(team->role), displayedModel)
                             : tr("角色 · 文字审阅者    模型 · %1").arg(displayedModel);
    box->addWidget(plainLabel(source, page));
    teamResultState_ = team;
    teamResultStatus_ = nullptr;
    teamResultMember_ = nullptr;
    teamResultError_ = nullptr;
    teamResultBody_ = nullptr;
    if (team) {
        teamResultMember_ = plainLabel({}, page);
        teamResultMember_->setObjectName(QStringLiteral("loomAiTeamResultMember"));
        box->addWidget(teamResultMember_);
        teamResultStatus_ = plainLabel({}, page);
        teamResultStatus_->setObjectName(QStringLiteral("loomAiTeamResultStatus"));
        box->addWidget(teamResultStatus_);
        teamResultError_ = plainLabel(team->error, page);
        teamResultError_->setObjectName(QStringLiteral("loomAiTeamResultError"));
        teamResultError_->setVisible(!team->error.isEmpty());
        box->addWidget(teamResultError_);
        updateTeamResultProgress();
    }
    if (copied) box->addWidget(plainLabel(tr("随分支复制的审阅记录"), page));
    const auto inputTitle = team ? tr("原始提问") : tr("审阅任务");
    box->addWidget(plainLabel(inputTitle, page));
    auto* input = new QPlainTextEdit(prompt, page);
    input->setObjectName(team ? QStringLiteral("loomAiTeamResultPrompt") : QStringLiteral("loomAiDelegatedReviewPrompt"));
    input->setAccessibleName(inputTitle);
    input->setReadOnly(true);
    input->setMaximumHeight(130);
    box->addWidget(input);
    if (team) {
        auto* body = teamResultBody_ = new QWidget(page);
        auto* layout = new QVBoxLayout(body);
        layout->setContentsMargins(0, 0, 0, 0);
        box->addWidget(body, 1);
        addChildReport(body, *layout, report, run, true);
    } else {
        addChildReport(page, *box, report, run, false);
    }

    ++scrollRevision_;
    conversationStack_->addWidget(page);
    conversationStack_->setCurrentWidget(page);
    retireDelegatedReviewPage(previous);
    back->setFocus();
}

void WorkbenchView::addChildReport(QWidget* container, QVBoxLayout& layout, const QString& report, const QString& run, bool team)
{
    if (report.isEmpty()) {
        const bool pending = team && teamResultState_ && teamResultState_->status.isEmpty();
        layout.addWidget(plainLabel(pending ? tr("结果尚未保存") : tr("未保存结果正文"), container));
        layout.addStretch();
        return;
    }
    const auto resultTitle = team ? tr("角色结果") : tr("审阅结果");
    layout.addWidget(plainLabel(resultTitle, container));
    auto* result = new LocalMarkdownBrowser(container);
    result->setObjectName(team ? QStringLiteral("loomAiTeamResultReport") : QStringLiteral("loomAiDelegatedReviewReport"));
    result->setAccessibleName(resultTitle);
    result->showMarkdown(report);
    layout.addWidget(result, 1);
    auto* exportReport = new QPushButton(tr("预览或导出报告…"), container);
    exportReport->setObjectName(team ? QStringLiteral("loomAiExportTeamResult") : QStringLiteral("loomAiExportDelegatedReview"));
    auto* page = delegatedReviewPage_.data();
    connect(exportReport, &QPushButton::clicked, page, [this, page, report, run] { showMarkdownReport(report, page, run); });
    layout.addWidget(exportReport, 0, Qt::AlignRight);
}

void WorkbenchView::showReference(const Reference& reference)
{
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiReferencePreview"));
    dialog->setWindowTitle(reference.label);
    dialog->resize(570, 330);
    auto* box = new QVBoxLayout(dialog);
    auto* text = new QPlainTextEdit(reference.text, dialog);
    text->setReadOnly(true);
    box->addWidget(text, 1);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    box->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    dialog->open();
}

bool WorkbenchView::historyImageCurrent(const QString& conversation, const QString& run, const QString& name) const
{
    return !historyRequired_ && !historyLoading_ && !conversation.isEmpty() && !run.isEmpty() && !name.isEmpty() &&
        activeId_ == conversation && transcriptSession_ == conversation &&
        std::any_of(messages_.cbegin(), messages_.cend(), [&](const Message& message) {
            return message.kind == Message::Kind::User && message.runId == run && message.imageName == name;
        });
}

bool WorkbenchView::historyImageOwnerMatches(const HistoryImageReference& reference) const
{
    return !reference.archived && historyAttachmentOwnerMatches(reference.conversation, reference.workspace);
}

bool WorkbenchView::historyAttachmentOwnerMatches(const QString& conversation, const QString& workspace) const
{
    if (conversation.isEmpty() || archivedSessions_->isChecked() ||
        (!allWorkspaces_ && workspace != selectedWorkspace_)) return false;
    if (historyImageScope_)
        return historyImageScope_->conversation == conversation && historyImageScope_->workspace == workspace &&
            !historyImageScope_->archived;
    const auto row = std::find_if(catalogSessions_.cbegin(), catalogSessions_.cend(), [&](const SessionSummary& item) {
        return item.id == conversation;
    });
    return row != catalogSessions_.cend() && !row->archived && row->workspaceId == workspace;
}

bool WorkbenchView::canUseHistoryImage(const HistoryImageReference& reference) const
{
    return !running_ && !delegatedReviewPage_ && canSendImage() && reference.routeRevision == historyImageRouteRevision_ &&
        historyImageOwnerMatches(reference) && historyImageCurrent(reference.conversation, reference.run, reference.name);
}

void WorkbenchView::setHistoryImageScope(const QString& conversation, const QString& workspace, bool archived)
{
    if (historyImageScope_ && historyImageScope_->conversation == conversation && historyImageScope_->workspace == workspace &&
        historyImageScope_->archived == archived) return;
    historyImageScope_ = HistoryImageScope{conversation, workspace, archived};
    closeWorkflowForm();
    closeWorkflowSchedules();
    setPlanReview(std::nullopt);
    setUserQuestion(std::nullopt);
    closeReportPreview();
    closeConversationDiagnostics();
    closeHistoryImage();
    dismissWorkspaceReadArtifact();
    const auto draft = drafts_.constFind(conversation);
    if (draft != drafts_.cend() &&
        ((draft->historyImage && (archived || draft->historyImage->workspace != workspace)) ||
         (draft->readArtifact && (archived || draft->readArtifact->source.workspace != workspace)))) clearComposerAttachment(conversation);
    updateControls();
}

void WorkbenchView::invalidateHistoryImageApproval(quint64 routeRevision)
{
    if (historyImageRouteRevision_ == routeRevision) return;
    historyImageRouteRevision_ = routeRevision;
    closeHistoryImage();
    dismissWorkspaceReadArtifact();
    QVector<QPair<QString, HistoryAttachment>> revoked;
    for (auto it = drafts_.begin(); it != drafts_.end(); ++it) {
        if (it->historyImage) it->historyImage->routeRevision = routeRevision;
        else if (it->readArtifact) it->readArtifact->source.routeRevision = routeRevision;
        else continue;
        it->upload = false;
        ++it->revision;
        revoked.append({it.key(), it->historyAttachment()});
    }
    for (const auto& item : revoked) notifyHistoryAttachmentApprovalRevoked(item.first, item.second);
    updateControls();
}

void WorkbenchView::invalidateWorkspaceReadArtifactApproval(quint64 routeRevision)
{
    invalidateHistoryImageApproval(routeRevision);
}

void WorkbenchView::chooseHistoryImage()
{
    if (!historyImage_ || !historyImage_->reference || !canUseHistoryImage(*historyImage_->reference)) return;
    const auto reference = *historyImage_->reference;
    clearComposerAttachment(reference.conversation);
    auto& draft = drafts_[reference.conversation];
    draft.historyImage = reference;
    draft.historyAttachmentChosenAt = draft.revision;
    if (historyImageDialog_) historyImageDialog_->accept();
    prompt_->setFocus();
    updateControls();
}

void WorkbenchView::updateHistoryImageActions()
{
    const bool available = !historyRequired_ && !historyLoading_ && !activeId_.isEmpty() && transcriptSession_ == activeId_;
    for (auto* button : scroll_->findChildren<QPushButton*>(QStringLiteral("loomAiOpenHistoryImage")))
        button->setEnabled(available);
}

void WorkbenchView::requestHistoryImage(const QString& conversation, const QString& run, const QString& name)
{
    if (!historyImageCurrent(conversation, run, name)) return;
    if (!historyImageDialog_) {
        historyImageDialog_ = new QDialog(this);
        historyImageDialog_->setAttribute(Qt::WA_DeleteOnClose);
        historyImageDialog_->setObjectName(QStringLiteral("loomAiHistoryImagePreview"));
        historyImageDialog_->setWindowTitle(tr("图片预览"));
        historyImageDialog_->resize(620, 450);
        auto* layout = new QVBoxLayout(historyImageDialog_);
        historyImageName_ = plainLabel({}, historyImageDialog_);
        historyImageStatus_ = plainLabel({}, historyImageDialog_);
        historyImageStatus_->setObjectName(QStringLiteral("loomAiHistoryImagePreviewStatus"));
        historyImageScroll_ = new QScrollArea(historyImageDialog_);
        historyImageScroll_->setAlignment(Qt::AlignCenter);
        historyImagePixels_ = new QLabel;
        historyImagePixels_->setObjectName(QStringLiteral("loomAiHistoryImagePixels"));
        historyImageScroll_->setWidget(historyImagePixels_);
        layout->addWidget(historyImageName_);
        layout->addWidget(historyImageStatus_);
        layout->addWidget(historyImageScroll_, 1);
        auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, historyImageDialog_);
        historyImageUse_ = actions->addButton(tr("引用到本轮"), QDialogButtonBox::ActionRole);
        historyImageUse_->setObjectName(QStringLiteral("loomAiUseHistoryImage"));
        historyImageUse_->setToolTip(tr("在当前会话使用支持图片的本机模型直接问答"));
        connect(historyImageUse_, &QPushButton::clicked, this, &WorkbenchView::chooseHistoryImage);
        connect(actions, &QDialogButtonBox::rejected, historyImageDialog_.data(), &QDialog::reject);
        layout->addWidget(actions);
        connect(historyImageDialog_.data(), &QDialog::finished, this, [this] {
            historyImage_.reset();
            historyImagePixels_->clear();
            historyImageUse_ = nullptr;
            historyImageDialog_.clear();
        });
    }
    historyImage_ = HistoryImageSelection{conversation, run, name};
    historyImageUse_->setEnabled(false);
    historyImagePixels_->clear();
    historyImagePixels_->setAccessibleName(tr("预览图片 · %1").arg(name));
    historyImageScroll_->hide();
    historyImageName_->setText(name);
    historyImageStatus_->setText(tr("正在读取图片…"));
    historyImageStatus_->show();
    if (!historyImageDialog_->isVisible()) historyImageDialog_->open();
    emit historyImageRequested(conversation, run);
}

void WorkbenchView::showHistoryImage(const QString& conversation, const QString& run, const QString& name,
                                     const QByteArray& encoded, const HistoryImageReference& reference)
{
    if (!historyImageDialog_ || !historyImage_ || !historyImage_->pending || historyImage_->conversation != conversation ||
        historyImage_->run != run || !historyImageCurrent(conversation, run, historyImage_->name)) return;
    historyImage_->pending = false;
    const auto image = name == historyImage_->name ? decodeHistoryImage(encoded) : QImage{};
    const auto pixmap = QPixmap::fromImage(image);
    if (pixmap.isNull()) {
        historyImageStatus_->setText(tr("无法预览这张图片。"));
        return;
    }
    historyImagePixels_->setPixmap(pixmap);
    historyImagePixels_->resize(pixmap.size());
    historyImageStatus_->hide();
    historyImageScroll_->show();
    const bool matchingType = (reference.mimeType == "image/png" && encoded.startsWith("\x89PNG\r\n\x1a\n")) ||
        (reference.mimeType == "image/jpeg" && encoded.startsWith("\xff\xd8\xff"));
    if (reference.conversation == conversation && reference.run == run && reference.name == name && matchingType &&
        reference.sha256 == QCryptographicHash::hash(encoded, QCryptographicHash::Sha256).toHex()) {
        historyImage_->reference = reference;
        historyImageUse_->setEnabled(canUseHistoryImage(reference));
    }
}

void WorkbenchView::closeHistoryImage()
{
    if (historyImageDialog_) historyImageDialog_->reject();
}

void WorkbenchView::showReport(const Message& message, QWidget* owner)
{
    showMarkdownReport(reportMarkdown(message), owner ? owner : this, message.runId);
}

bool WorkbenchView::reportSourceCurrent(const QWidget* owner, const QString& run, const QString& markdown) const
{
    if (historyRequired_ || activeId_ != transcriptSession_) return false;
    if (delegatedReviewPage_) {
        return owner == delegatedReviewPage_ && delegatedReview_ && delegatedReview_->run == run &&
            delegatedReviewCurrent(activeId_, run, delegatedReview_->childId, delegatedReview_->teamRole);
    }
    if (owner != this && owner != deliverablesDialog_) return false;
    return std::any_of(messages_.cbegin(), messages_.cend(), [&](const Message& message) {
        return message.kind == Message::Kind::Assistant && message.runId == run && reportMarkdown(message) == markdown;
    });
}

bool WorkbenchView::reportPreviewCurrent() const
{
    return reportPreview_ && reportPreview_->dialog && reportPreview_->conversation == activeId_ &&
        reportSourceCurrent(reportPreview_->dialog->parentWidget(), reportPreview_->run, reportPreview_->markdown);
}

void WorkbenchView::closeReportPreview(QWidget* owner)
{
    if (!reportPreview_ || !reportPreview_->dialog ||
        (owner && reportPreview_->dialog->parentWidget() != owner)) return;
    reportPreview_->dialog->reject();
}

void WorkbenchView::closeReportExportPicker()
{
    if (!reportPreview_ || !reportPreview_->picker) return;
    const auto picker = reportPreview_->picker;
    reportPreview_->picker.clear();
    picker->reject();
}

void WorkbenchView::showMarkdownReport(QString markdown, QWidget* owner, const QString& run)
{
    if (!markdown.endsWith('\n')) markdown += '\n';
    if (historyLoading_ || !reportSourceCurrent(owner, run, markdown)) return;
    closeReportPreview();
    auto* dialog = new QDialog(owner);
    reportPreview_ = ReportPreview{dialog, {}, activeId_, run, std::move(markdown)};
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("loomAiReportPreview");
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        dialog->setObjectName({});
        if (!reportPreview_ || reportPreview_->dialog != dialog) return;
        closeReportExportPicker();
        reportPreview_.reset();
    });
    if (auto* parentDialog = qobject_cast<QDialog*>(owner))
        connect(parentDialog, &QDialog::finished, dialog, &QDialog::reject);
    dialog->setWindowTitle(tr("报告预览"));
    dialog->resize(640, 440);
    auto* box = new QVBoxLayout(dialog);
    auto* scroll = new QScrollArea(dialog);
    scroll->setWidgetResizable(true);
    scroll->setWidget(new MarkdownView(reportPreview_->markdown));
    box->addWidget(scroll, 1);
    auto* status = plainLabel({}, dialog);
    status->setObjectName("loomAiExportStatus");
    box->addWidget(status);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* save = actions->addButton(tr("导出 Markdown…"), QDialogButtonBox::ActionRole);
    save->setObjectName("loomAiExport");
    auto* savePdf = actions->addButton(tr("导出 PDF…"), QDialogButtonBox::ActionRole);
    savePdf->setObjectName("loomAiExportPdf");
    box->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    auto choosePath = [this, dialog, status](bool pdf) {
        if (historyLoading_ || !reportPreviewCurrent() || reportPreview_->dialog != dialog ||
            reportPreview_->picker || !dialog->isVisible()) return;
        auto* picker = new QFileDialog(dialog, pdf ? tr("导出 PDF") : tr("导出 Markdown"));
        reportPreview_->picker = picker;
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setObjectName(pdf ? QStringLiteral("loomAiExportPdfPath") : QStringLiteral("loomAiExportPath"));
        picker->setAcceptMode(QFileDialog::AcceptSave);
        picker->setFileMode(QFileDialog::AnyFile);
        picker->setNameFilter(pdf ? tr("PDF (*.pdf)") : tr("Markdown (*.md)"));
        picker->setDefaultSuffix(pdf ? QStringLiteral("pdf") : QStringLiteral("md"));
        picker->selectFile(pdf ? tr("回答.pdf") : tr("回答.md"));
        connect(picker, &QFileDialog::finished, dialog, [this, dialog, picker] {
            picker->setObjectName({});
            if (reportPreview_ && reportPreview_->dialog == dialog && reportPreview_->picker == picker)
                reportPreview_->picker.clear();
        });
        connect(picker, &QFileDialog::fileSelected, dialog, [this, dialog, picker, status, pdf](const QString& path) {
            if (historyLoading_ || !reportPreviewCurrent() || reportPreview_->dialog != dialog ||
                reportPreview_->picker != picker || !dialog->isVisible()) return;
            reportPreview_->picker.clear();
            if (!QFileInfo(path).isAbsolute() || !(pdf ? saveReportPdf(path, reportPreview_->markdown)
                                                      : saveMarkdownReport(path, reportPreview_->markdown))) {
                status->setText(tr("导出失败。请选择可写的位置后重试。"));
                return;
            }
            status->setText(tr("已导出到 %1").arg(QDir::toNativeSeparators(path)));
        });
        picker->open();
    };
    connect(save, &QPushButton::clicked, dialog, [choosePath] { choosePath(false); });
    connect(savePdf, &QPushButton::clicked, dialog, [choosePath] { choosePath(true); });
    dialog->open();
}

} // namespace loom::ai::ui
