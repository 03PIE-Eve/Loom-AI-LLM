#pragma once

#include "history_excerpt.hpp"
#include "goal_editor.hpp"
#include "scheduled_workflow_dialog.hpp"
#include "user_question_card.hpp"
#include "workflow_schedule_view.hpp"
#include <loom_ai/agent_presets.hpp>
#include <loom_ai/plan_review.hpp>
#include <loom_ai/team_text.hpp>
#include <loom_ai/workflow_template.hpp>
#include "workspace_browser.hpp"
#include "workspace_directory_reference.hpp"
#include "workspace_read_artifact_view.hpp"
#include "workspace_review_pane.hpp"
#include "workspace_search_view.hpp"

#include <QByteArray>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <optional>

class QCheckBox;
class QComboBox;
class QFrame;
class QListWidget;
class QFileDialog;
class QHBoxLayout;
class QDialog;
class QJsonDocument;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QUrl;
class QScrollArea;
class QStackedWidget;
class QVBoxLayout;

namespace loom_ai {
struct ContextSummaryTurn;
struct ConversationStatistics;
}

namespace loom::ai::ui {

class ComposerMenu;
class ContextSummaryDialog;
class ConversationDiagnosticsDialog;

class TranscriptNavigation;
struct TranscriptEntry;

struct SessionSummary {
    QString id;
    QString title;
    bool running = false;
    bool pinned = false;
    bool archived = false;
    QString workspaceId;
    bool operator==(const SessionSummary& other) const
    {
        return id == other.id && title == other.title && running == other.running && pinned == other.pinned &&
            archived == other.archived && workspaceId == other.workspaceId;
    }
};

struct WorkspaceSummary {
    QString id, title, rootPath;
    bool operator==(const WorkspaceSummary& other) const
    { return id == other.id && title == other.title && rootPath == other.rootPath; }
};

struct HistorySearchHit {
    QString sessionId, runId, title, snippet;
    bool answer = false;
};
enum class HistorySearchOrder { Recent, Relevance, LiteralFallback };

struct Reference {
    QString label;
    QString text;
    QString materialId;
};

struct HistoryImageReference {
    QString conversation, run, workspace, name, mimeType;
    QByteArray sha256;
    bool archived = false;
    quint64 routeRevision = 0;

    bool operator==(const HistoryImageReference& other) const
    {
        return conversation == other.conversation && run == other.run && workspace == other.workspace &&
            name == other.name && mimeType == other.mimeType && sha256 == other.sha256 &&
            archived == other.archived && routeRevision == other.routeRevision;
    }
};

struct PlanStep {
    QString id, text;
    bool checked = false;
    bool operator==(const PlanStep& other) const { return id == other.id && text == other.text && checked == other.checked; }
};

enum class DeliverableKind { None, Plan, MaterialSummary, WorkflowReport };

struct WorkflowRunView {
    loom_ai::ports::WorkflowRunSnapshot snapshot;
    bool canResume = false;
    bool canCancel = false;
    bool operator==(const WorkflowRunView& other) const;
};

struct TeamResultLink {
    QString childId;
    loom_ai::ports::TeamTextRole role;
    bool operator==(const TeamResultLink& other) const { return childId == other.childId && role == other.role; }
};

struct TeamRoleProgress {
    QString childId, member;
    loom_ai::ports::WorkflowStatus status;
    bool operator==(const TeamRoleProgress& other) const
    { return childId == other.childId && member == other.member && status == other.status; }
};

struct TeamResultSelection {
    QString run, childId;
    loom_ai::ports::TeamTextRole role;
    bool saved;
};

struct Message {
    enum class Kind { User, Assistant, Tool, System };

    Kind kind = Kind::Assistant;
    QString text;
    QString detail;
    QVector<Reference> references;
    QString runId;
    QString retryTaskId;
    QVector<PlanStep> planSteps;
    QString workspaceReview;
    QString workspaceSearch;
    bool hasWorkspaceSearchArtifact = false;
    bool workspaceSearchRequiresLookup = false;
    QString imageName;
    QString delegatedReviewChildId;
    DeliverableKind deliverable = DeliverableKind::None;
    bool hasWorkspaceReadArtifact = false;
    std::optional<WorkflowRunView> workflow;
    QVector<TeamResultLink> teamResults;
};

struct Approval {
    QString id;
    QString title;
    QString detail;
    QString runId;
    bool canRetainReadArtifact = false;
};

enum class PlanReviewViewState { Pending, Decided, Approved, Rejected, Expired };

struct PlanReviewView {
    QString conversation, workspace, runId;
    QByteArray draftSha256;
    QStringList steps;
    PlanReviewViewState state = PlanReviewViewState::Pending;
    loom_ai::ports::PlanReviewChoice choice = loom_ai::ports::PlanReviewChoice::Unspecified;
    bool canDecide = false;

    bool operator==(const PlanReviewView& other) const
    {
        return conversation == other.conversation && workspace == other.workspace && runId == other.runId &&
            draftSha256 == other.draftSha256 && steps == other.steps && state == other.state &&
            choice == other.choice && canDecide == other.canDecide;
    }
};

struct ModelSettings {
    QString provider = QStringLiteral("vllm");
    QString model = QStringLiteral("qwen35-4b");
    QString endpoint = QStringLiteral("http://127.0.0.1:8000/v1/chat/completions");
    bool hasApiKey = false;
    bool imageInputEnabled = false;
    bool autoCompactContext = false;
    bool autoTitle = false;
};

struct PresetChoice {
    QString id;
    QString label;
    bool acceptsMaterials = false;
};

/** @brief Owner-thread view. Session and run identities originate with the controller. */
class WorkbenchView final : public QWidget {
    Q_OBJECT

public:
    explicit WorkbenchView(QWidget* parent = nullptr);
    ~WorkbenchView() override;

    void setSessions(const QVector<SessionSummary>& sessions, const QString& activeId, const QString& activeTitle = {});
    void setSessionCatalogLayout(const QString& mode, const QStringList& collapsedWorkspaceIds);
    void setSessionOrderMode(const QString& mode);
    void setCatalogFilter(const QString& title, bool archived);
    void setWorkspaces(const QVector<WorkspaceSummary>& workspaces, const QString& selectedId, bool allWorkspaces);
    void setIndexedHistorySearch(bool enabled);
    void closeHistorySearch();
    void setHistorySearchResults(const QString& requestId, const QVector<HistorySearchHit>& hits, const QString& error = {},
                                 HistorySearchOrder order = HistorySearchOrder::Recent);
    void revealHistoryHit(const QString& sessionId, const QString& runId, bool answer);
    void setTranscript(const QVector<Message>& messages, const QString& draft = {});
    void showHistoryImage(const QString& conversation, const QString& run, const QString& name,
                          const QByteArray& encoded, const HistoryImageReference& reference = {});
    void closeHistoryImage();
    void setHistoryImageScope(const QString& conversation, const QString& workspace, bool archived);
    void invalidateHistoryImageApproval(quint64 routeRevision);
    std::optional<HistoryImageReference> submittedHistoryImage(const QString& origin, const QString& submissionId) const;
    bool historyImageApprovalCurrent(const QString& origin, const QString& submissionId) const;
    void showDelegatedReview(const QString& conversation, const QString& run, const QString& childId,
                             const QString& prompt, const QString& report, const QString& model, bool copied);
    void showTeamResult(const QString& conversation, const QString& run, const QString& childId,
                        loom_ai::ports::TeamTextRole role, const QString& prompt, const QString& report,
                        const QString& model, const QString& status, const QString& error);
    std::optional<TeamResultSelection> selectedTeamResult() const;
    void showTeamProgress(const QString& conversation, const QString& run, const QString& childId,
                          loom_ai::ports::TeamTextRole role, const QString& prompt, const QString& model);
    void setTeamProgress(const QString& conversation, const QString& run, const QVector<TeamRoleProgress>& roles);
    void rejectTeamResult(const QString& conversation, const QString& run, const QString& childId);
    void closeDelegatedReview();
    void closeDeliverables();
    void setConversationStatistics(const QString& conversation, const loom_ai::ConversationStatistics& statistics);
    void closeConversationStatistics();
    void showConversationDiagnostics(const QString& conversation, const QString& request,
                                     const QJsonDocument& diagnostic, const QVector<QString>& codes = {});
    void setStreamingDraft(const QString& draft);
    void setRunState(bool running, bool stopping = false);
    void setModelSettings(const ModelSettings& settings);
    void setGoalState(GoalPanelState state);
    void setAgentAvailable(bool available, const QString& reason = {});
    void setPresets(const QVector<PresetChoice>& choices, const QString& selectedId);
    void setWorkflowTemplates(const QVector<loom_ai::ports::WorkflowTemplateDefinition>& templates);
    void setWorkflowScheduleAccess(bool manage, bool once, bool recurring);
    void showWorkflowSchedules(const QString& conversation, const QString& workspace, const QVector<WorkflowScheduleRow>& rows);
    void invalidateWorkflowScheduleApproval();
    void setApproval(const Approval& approval);
    void setPlanReview(std::optional<PlanReviewView> review);
    void setUserQuestion(std::optional<UserQuestionView> current, QVector<UserQuestionView> earlier = {});
    void setHistoryRequired(bool required, bool canChoose = false);
    void setHistoryLoading(bool loading);
    void showStatus(const QString& text);
    void setContextSummaryState(bool canGenerate, bool stored, bool matchesRoute = true);
    void openContextSummary(const QString& dialogId, const QString& conversationId,
                            const QVector<loom_ai::ContextSummaryTurn>& turns, const QUrl& endpoint,
                            const QString& model, const QString& activeText = {});
    void setContextSummaryResult(const QString& dialogId, const QString& preview, const QString& error = {});
    void closeContextSummary(const QString& dialogId);

    /** @brief Clear only the draft whose send was accepted, even if it created the first session. */
    void acceptSend(const QString& originSession, const QString& submissionId, const QString& admittedSession = {});
    void rejectSend(const QString& originSession, const QString& submissionId);
    void setRemindersVisible(bool value);
    void setScheduledWorkflowAvailable(bool available);
    void setScheduledWorkflowAccess(bool manage, bool create);
    void setScheduledWorkflowAccess(bool manage, bool once, bool recurring);
    void showScheduledWorkflows(const QString& conversation, const QVector<ScheduledWorkflowRow>& rows);
    void showScheduledWorkflowReview(const QString& conversation, const ScheduledWorkflowReview& review);
    void showScheduledWorkflowError(const QString& conversation, const QString& requestId, const QString& text);
    void dismissScheduledWorkflows();
    void appendReminderDraft(const QString& session, const QString& text);
    WorkspaceBrowser* fileBrowser() const { return fileBrowser_; }
    void setFileScope(const QString& workspace, const files::WorkspaceRoot& root, bool available);
    void attachWorkspaceBrowser(files::WorkspaceBrowserPort&, plugin_runtime::CancellationToken);
    void detachWorkspaceBrowser();
    void setReviewScope(WorkspaceReviewScope scope);
    void setWorkspaceSearchScope(loom_ai::ports::WorkspaceSearchScope scope, QString skillGeneration = {});
    loom_ai::ports::WorkspaceSearchScope goalWorkspaceSearchScope() const;
    void showWorkspaceSearchArtifact(const QString& conversation, const QString& metadata,
                                     const std::optional<loom_ai::ports::WorkspaceSearchArtifact>& artifact);
    void dismissWorkspaceSearchArtifact();
    void setWorkspaceReadArtifactAvailable(bool available);
    void showWorkspaceReadArtifact(const QString& conversation, const QString& run,
                                  const std::optional<WorkspaceReadArtifactReference>& reference, const QByteArray& utf8 = {});
    void dismissWorkspaceReadArtifact();
    std::optional<WorkspaceReadArtifactExcerpt> submittedWorkspaceReadArtifact(const QString& origin, const QString& submissionId) const;
    bool workspaceReadArtifactApprovalCurrent(const QString& origin, const QString& submissionId) const;
    void invalidateWorkspaceReadArtifactApproval(quint64 routeRevision);
    loom_ai::ports::WorkspaceSearchScope submittedSearch(const QString& session, const QString& submission) const;
    QString submittedSearchSkillGeneration(const QString& session, const QString& submission) const;
    QVector<loom_ai::ports::AgentPreset> submittedSkills(const QString& session, const QString& submission) const;
    WorkspaceReviewScope submittedReview(const QString& originSession, const QString& submissionId) const;
    void openWorkspaceReview(const QString& metadata, std::shared_ptr<const ReviewReport> report);
    WorkspaceFileDraft submittedFile(const QString& originSession, const QString& submissionId) const;
    HistoryExcerpt submittedExcerpt(const QString& originSession, const QString& submissionId) const;
    void setDirectoryCandidates(quint64 request, const QStringList& directories);
    QVector<WorkspaceDirectoryReference> submittedDirectories(const QString& origin, const QString& submissionId) const;

Q_SIGNALS:
    void newSessionRequested();
    void contextSummaryOpenRequested(const QString& conversationId);
    void contextSummaryGenerateRequested(const QString& dialogId, const QString& endRunId);
    void contextSummaryCancelRequested(const QString& dialogId);
    void contextSummaryApplyRequested(const QString& dialogId);
    void fullHistoryRequested(const QString& conversationId);
    void sessionRequested(const QString& id);
    void sessionCatalogLayoutRequested(const QString& mode, const QStringList& collapsedWorkspaceIds);
    void sessionOrderModeRequested(const QString& mode);
    void sessionReorderRequested(const QString& sourceId, const QString& targetId, bool before);
    void workspaceRequested(const QString& id, bool allWorkspaces);
    void createWorkspaceRequested(const QString& title);
    void renameWorkspaceRequested(const QString& id, const QString& title);
    void removeWorkspaceRequested(const QString& id);
    void moveSessionRequested(const QString& sessionId, const QString& workspaceId);
    void historySearchRequested(const QString& requestId, const QString& query);
    void indexedHistorySearchRequested(bool enabled);
    void historyHitRequested(const QString& sessionId, const QString& runId, bool answer);
    void historyImageRequested(const QString& conversation, const QString& run);
    void openHistoryRequested();
    void goalRequested(const QString& conversation, const QString& goalId, quint64 revision, GoalAction action,
                       const QString& objective, int roundLimit, const ModelSettings& settings, bool modelControl,
                       const QString& workspaceId, const std::optional<loom_ai::ports::WorkspaceSearchScope>& search,
                       const QString& searchGeneration);
    void sendRequested(const QString& text, const QString& materialPath,
                       bool allowMaterialUpload, bool agentMode, const QString& submissionId, const QString& presetId);
    void imageSendRequested(const QString& prompt, const QString& path, bool approved, const QString& submissionId,
                            const QByteArray& sourceSha256);
    void historyImageSendRequested(const QString& prompt, bool approved, const QString& submissionId);
    void historyImageApprovalRevoked(const QString& origin);
    void workspaceReadArtifactSendRequested(const QString& prompt, bool approved, const QString& submissionId);
    void workspaceReadArtifactApprovalRevoked(const QString& origin);
    void presetRequested(const QString& conversationId, const QString& presetId);
    void workflowRequested(const QString& templateId, const QVector<loom_ai::ports::WorkflowTextField>& fields);
    void workflowResumeRequested(const loom_ai::ports::WorkflowRunIdentity& identity);
    void workflowCancelRequested(const loom_ai::ports::WorkflowRunIdentity& identity);
    void workflowScheduleRequested(const QString& conversation, const QString& workspace, const WorkflowScheduleDraft& draft);
    void workflowSchedulesRequested(const QString& conversation, const QString& workspace);
    void workflowScheduleCancelRequested(const QString& conversation, const QString& workspace, const QString& id);
    void stopRequested();
    void modelSettingsRequested(const QString& provider, const QString& model,
                                const QString& endpoint, const QString& apiKey, bool clearApiKey, bool imageInputEnabled,
                                bool autoCompactContext, bool autoTitle);
    void approvalRequested(const QString& id, bool allow);
    void workspaceReadApprovalRequested(const QString& id, bool allow, bool retainOriginal);
    void planReviewDecisionRequested(const QString& runId, const QByteArray& draftSha256, loom_ai::ports::PlanReviewChoice choice);
    void userQuestionSubmitted(const QString& runId, const loom_ai::ports::UserQuestionSubmission& submission);
    void userQuestionCancelled(const QString& runId, const QByteArray& digest);
    void planStepCheckRequested(const QString& conversationId, const QString& runId, const QString& stepId, bool checked);
    void renameSessionRequested(const QString& id, const QString& title);
    void pinSessionRequested(const QString& id, bool pinned);
    void archiveSessionRequested(const QString& id, bool archived);
    void catalogFilterRequested(const QString& literalTitle, bool archived);
    void branchRequested(const QString& runId);
    void remindersRequested();
    void scheduledWorkflowsRequested(const QString& conversation);
    void scheduledWorkflowReviewRequested(const QString& conversation, const ScheduledWorkflowDraft& draft);
    void scheduledWorkflowConfirmRequested(const QString& conversation, const QString& id);
    void scheduledWorkflowCancelRequested(const QString& conversation, const QString& id);
    void workspaceReviewRequested(const QString& conversation, const QString& run);
    void delegatedReviewRequested(const QString& conversation, const QString& run, const QString& childId);
    void conversationDiagnosticsRequested(const QString& conversation, const QString& request);
    void workspaceSearchArtifactRequested(const QString& conversation, const QString& run);
    void workspaceReadArtifactRequested(const QString& conversation, const QString& run);
    void workspaceRootRequested(const QString& workspace, const QString& path);
    void workspaceBrowserSelectionInvalidated();
    void directoryCandidatesRequested(quint64 request, const QString& workspace, const files::WorkspaceRoot& root,
                                      const QString& relativeParent);
    void directoryCandidatesCancelled();
    void retryRequested(const QString& taskId);

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    enum class HistoryAttachment { None, Image, WorkspaceReadArtifact };
    struct DirectoryMention {
        int start, length;
        WorkspaceDirectoryReference reference;
    };
    struct ComposerDraft {
        QString text;
        QString materialPath;
        QString imagePath;
        QByteArray imageSha256;
        std::optional<HistoryImageReference> historyImage;
        std::optional<WorkspaceReadArtifactExcerpt> readArtifact;
        QString readArtifactPreview;
        quint64 historyAttachmentChosenAt = 0;
        HistoryExcerpt excerpt;
        QString excerptPreview;
        WorkspaceFileDraft file;
        QVector<DirectoryMention> directories;
        bool upload = false;
        quint64 revision = 0;
        bool hasMaterial() const
        { return !materialPath.isEmpty() || !imagePath.isEmpty() || historyImage || readArtifact || !excerpt.runId.isEmpty() || !file.digest.isEmpty(); }
        HistoryAttachment historyAttachment() const
        {
            if (historyImage) return HistoryAttachment::Image;
            return readArtifact ? HistoryAttachment::WorkspaceReadArtifact : HistoryAttachment::None;
        }
        void clearAttachment()
        {
            materialPath.clear();
            imagePath.clear();
            imageSha256.clear();
            historyImage.reset();
            readArtifact.reset();
            readArtifactPreview.clear();
            historyAttachmentChosenAt = 0;
            excerpt = {};
            excerptPreview.clear();
            file = {};
            upload = false;
        }
    };

    void buildPage();
    void buildDirectoryPresentation();
    void chooseDirectoryMention(int start, const QString& relative, const QString& mention);
    void updateDirectoryCompletionAvailability();
    void updateDirectoryDraftHighlights();
    void buildConversationStatistics();
    void openConversationDiagnostics();
    void closeConversationDiagnostics();
    void retireContextSummary();
    void validateContextSummarySource();
    void sessionMenu(const QPoint& point);
    void buildSessionCatalog(QVBoxLayout& layout, QWidget* sidebar);
    void rebuildSessionCatalog();
    void selectCatalogSession(QTreeWidgetItem* expandedWorkspace = nullptr);
    void revealCatalogSession(const QString& session);
    void notifySessionCatalogLayout();
    void requestSessionReorder(const QString& sourceId, const QString& targetId, bool before);
    void buildWorkspaceSelector(QVBoxLayout& layout, QWidget* sidebar);
    void showWorkspaceActions();
    void showWorkspaceMenu(const QString& id, const QString& name, const QPoint& anchor);
    void appendWorkspaceMoves(QMenu& menu, const QString& sessionId, const QString& fromWorkspace);
    void openHistorySearch();
    void buildComposer(QVBoxLayout& layout);
    void buildApproval(QVBoxLayout& layout);
    bool planReviewScopeCurrent() const;
    bool userQuestionScopeCurrent(const loom_ai::ports::UserQuestionScope& scope) const;
    bool canLaunchWorkflow() const;
    bool hasWorkflowTemplate(const QString& id) const;
    bool workflowActionCurrent(const loom_ai::ports::WorkflowRunIdentity& identity, bool resume) const;
    void openWorkflowTemplates();
    void openWorkflowForm(const loom_ai::ports::WorkflowTemplateDefinition& definition);
    void closeWorkflowForm();
    void updateWorkflowControls();
    void addWorkflowRun(QVBoxLayout& layout, const Message& message);
    bool canScheduleTemplate() const;
    bool workflowScheduleOwnerCurrent(const QString& conversation, const QString& workspace) const;
    void openWorkflowScheduleEditor(const loom_ai::ports::WorkflowTemplateDefinition& definition,
                                    QVector<loom_ai::ports::WorkflowTextField> fields);
    void openWorkflowScheduleApproval(const QString& conversation, const QString& workspace,
                                      const loom_ai::ports::WorkflowTemplateDefinition& definition, WorkflowScheduleDraft draft);
    void closeWorkflowScheduleEditor();
    void openWorkflowSchedules();
    void closeWorkflowSchedules();
    void updateWorkflowScheduleControls();
    void chooseMaterial();
    void chooseImage();
    void clearComposerAttachment(const QString& origin);
    void revokeHistoryAttachmentApproval(const QString& origin);
    void notifyHistoryAttachmentApprovalRevoked(const QString& origin, HistoryAttachment attachment);
    bool canSendImage() const;
    void chooseExcerpt(const Message& answer);
    void openModelSettings();
    void openGoal();
    void openScheduledWorkflows();
    void updateScheduledWorkflowAction();
    void retireScheduledWorkflowReview();
    bool mayCreateScheduledWorkflow(bool recurring) const;
    bool scheduledWorkflowCurrent(const QString& conversation) const;
    void updateControls();
    void submit();
    void renderMessages();
    TranscriptEntry addMessage(const Message& message, int index);
    void followEndAfterLayout();
    void showReference(const Reference& reference);
    void requestHistoryImage(const QString& conversation, const QString& run, const QString& name);
    void updateHistoryImageActions();
    bool historyImageCurrent(const QString& conversation, const QString& run, const QString& name) const;
    bool historyImageOwnerMatches(const HistoryImageReference& reference) const;
    bool historyAttachmentOwnerMatches(const QString& conversation, const QString& workspace) const;
    bool canUseHistoryImage(const HistoryImageReference& reference) const;
    void chooseHistoryImage();
    bool workspaceReadArtifactCurrent(const QString& conversation, const QString& run) const;
    bool workspaceReadArtifactReferenceCurrent(const WorkspaceReadArtifactReference& reference) const;
    bool canUseWorkspaceReadArtifact(const WorkspaceReadArtifactReference& reference) const;
    void chooseWorkspaceReadArtifactExcerpt();
    void requestWorkspaceReadArtifact(const QString& conversation, const QString& run);
    void updateWorkspaceReadArtifactActions();
    void updateWorkspaceReadArtifactSelection();
    void showReport(const Message& message, QWidget* owner = nullptr);
    void showMarkdownReport(QString markdown, QWidget* owner, const QString& run);
    bool reportSourceCurrent(const QWidget* owner, const QString& run, const QString& markdown) const;
    bool reportPreviewCurrent() const;
    void closeReportPreview(QWidget* owner = nullptr);
    void closeReportExportPicker();
    void openDeliverables();
    void updateDeliverables();
    void openDelegatedReviewCatalog(QPushButton* anchor);
    void updateDelegatedReviewActions();
    void updateDelegatedReviewParentTitle();
    void requestDelegatedReview(const QString& conversation, const QString& run, const QString& childId, QWidget* origin,
                                std::optional<loom_ai::ports::TeamTextRole> teamRole = {});
    bool delegatedReviewCurrent(const QString& conversation, const QString& run, const QString& childId,
                                std::optional<loom_ai::ports::TeamTextRole> teamRole) const;
    struct TeamResultState {
        loom_ai::ports::TeamTextRole role;
        QString status, error;
    };
    void showChildSession(const QString& conversation, const QString& run, const QString& childId,
                          const QString& prompt, const QString& report, const QString& model, bool copied,
                          const std::optional<TeamResultState>& team);
    void addChildReport(QWidget* page, QVBoxLayout& layout, const QString& report, const QString& run, bool team);
    const TeamRoleProgress* teamRoleProgress(const QString& run, const QString& childId) const;
    void updateTeamResultProgress();
    void retireDelegatedReviewPage(QWidget* page);
    void returnFromDelegatedReview();
    void removeWorkspaceBrowser();
    void invalidateWorkspaceBrowserSelection();
    void showFiles();
    void hideFiles();
    void openFileHit(const WorkspaceSearchHit&, const QString& literalQuery);
    bool workspaceSearchRecordCurrent(const QString& conversation, const WorkspaceSearchRecord&) const;
    void selectWorkspaceAttachment(const WorkspaceFileDraft&);
    QString selectedFileDirectory(const files::WorkspaceSearchScope&) const;

    QTreeWidget* sessions_ = nullptr;
    QComboBox* sessionCatalogMode_ = nullptr;
    QComboBox* sessionOrderMode_ = nullptr;
    int confirmedSessionOrderIndex_ = 0;
    QVector<SessionSummary> catalogSessions_;
    QHash<QString, QTreeWidgetItem*> sessionItems_;
    QSet<QString> collapsedWorkspaceIds_;
    bool sessionCatalogDirty_ = true;
    QLineEdit* sessionSearch_ = nullptr;
    QCheckBox* archivedSessions_ = nullptr;
    QComboBox* workspaceSelector_ = nullptr;
    WorkspaceBrowser* fileBrowser_ = nullptr;
    QHBoxLayout* pageLayout_ = nullptr;
    std::unique_ptr<files::WorkspaceBrowserPanel> contributedBrowser_;
    plugin_runtime::CancellationToken contributedBrowserLifetime_;
    files::WorkspaceBrowserScope fileScope_;
    QString contributedDirectory_;
    quint64 browserEpoch_ = 0;
    WorkspaceReviewPane* reviewPane_ = nullptr;
    QCheckBox* reviewTurn_ = nullptr;
    WorkspaceReviewScope reviewRoot_;
    loom_ai::ports::WorkspaceSearchScope workspaceSearchRoot_;
    QString workspaceSearchSkillGeneration_;
    QComboBox* workspaceSearchScope_ = nullptr;
    QPointer<QDialog> workspaceSearchResults_;
    struct WorkspaceReadArtifactPreview {
        QString conversation, run;
        bool pending = true;
        std::optional<WorkspaceReadArtifactReference> source;
    };
    bool workspaceReadArtifactAvailable_ = false;
    std::optional<WorkspaceReadArtifactPreview> workspaceReadArtifactPreview_;
    QPointer<QDialog> workspaceReadArtifactDialog_;
    QLabel* workspaceReadArtifactStatus_ = nullptr;
    QPlainTextEdit* workspaceReadArtifactText_ = nullptr;
    QPushButton* workspaceReadArtifactUse_ = nullptr;
    QPushButton* browseFiles_ = nullptr;
    QPushButton* workspaceActions_ = nullptr;
    QPushButton* historySearch_ = nullptr;
    QPointer<QDialog> historySearchDialog_;
    struct HistoryImageSelection {
        QString conversation, run, name;
        bool pending = true;
        std::optional<HistoryImageReference> reference;
    };
    struct HistoryImageScope {
        QString conversation, workspace;
        bool archived = false;
    };
    std::optional<HistoryImageSelection> historyImage_;
    std::optional<HistoryImageScope> historyImageScope_;
    quint64 historyImageRouteRevision_ = 0;
    QPointer<QDialog> historyImageDialog_;
    QLabel* historyImageName_ = nullptr;
    QLabel* historyImageStatus_ = nullptr;
    QLabel* historyImagePixels_ = nullptr;
    QScrollArea* historyImageScroll_ = nullptr;
    QPushButton* historyImageUse_ = nullptr;
    QString searchRequest_;
    bool indexedHistorySearch_ = false;
    QVector<WorkspaceSummary> workspaces_;
    QString selectedWorkspace_;
    bool allWorkspaces_ = true;
    QPushButton* sidebarToggle_ = nullptr;
    QPushButton* newSession_ = nullptr;
    QPushButton* openHistory_ = nullptr;
    QLabel* title_ = nullptr;
    QStackedWidget* conversationStack_ = nullptr;
    QWidget* parentConversationPage_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QPushButton* delegatedReviewsButton_ = nullptr;
    QPushButton* deliverablesButton_ = nullptr;
    QPointer<QDialog> deliverablesDialog_;
    struct ReportPreview {
        QPointer<QDialog> dialog;
        QPointer<QFileDialog> picker;
        QString conversation, run, markdown;
    };
    std::optional<ReportPreview> reportPreview_;
    QPushButton* statisticsButton_ = nullptr;
    QDialog* statisticsDialog_ = nullptr;
    QPushButton* diagnosticsButton_ = nullptr;
    QPointer<ConversationDiagnosticsDialog> diagnosticsDialog_;
    QString diagnosticsRequest_;
    QMenu* delegatedReviewsMenu_ = nullptr;
    struct DelegatedReviewSelection {
        QString conversation, run, childId;
        QPointer<QWidget> origin;
        int parentScroll = 0;
        std::optional<loom_ai::ports::TeamTextRole> teamRole;
    };
    std::optional<DelegatedReviewSelection> delegatedReview_;
    std::optional<DelegatedReviewSelection> pendingDelegatedReview_;
    QPointer<QWidget> delegatedReviewPage_;
    QPushButton* delegatedReviewParentButton_ = nullptr;
    QPushButton* delegatedReviewCatalogButton_ = nullptr;
    std::optional<TeamResultState> teamResultState_;
    QLabel* teamResultStatus_ = nullptr;
    QLabel* teamResultMember_ = nullptr;
    QLabel* teamResultError_ = nullptr;
    QWidget* teamResultBody_ = nullptr;
    QString teamProgressRun_;
    QVector<TeamRoleProgress> teamProgress_;
    QHash<QString, QPushButton*> teamProgressButtons_;
    QPushButton* summaryButton_ = nullptr;
    QPushButton* goalButton_ = nullptr;
    QPointer<QDialog> goalDialog_;
    GoalPanelState goalState_;
    QPushButton* remindersButton_ = nullptr;
    QPushButton* scheduledWorkflowButton_ = nullptr;
    QPointer<ScheduledWorkflowDialog> scheduledWorkflowDialog_;
    QPointer<QDialog> scheduledWorkflowReview_;
    bool scheduledWorkflowManage_ = false;
    bool scheduledWorkflowCreateOnce_ = false;
    bool scheduledWorkflowCreateRecurring_ = false;
    bool scheduledWorkflowOwnerArchived_ = false;
    QPointer<ContextSummaryDialog> summaryDialog_;
    bool summaryCanGenerate_ = false;
    bool summaryStored_ = false;
    TranscriptNavigation* navigation_ = nullptr;
    quint64 scrollRevision_ = 0;
    QVBoxLayout* messagesLayout_ = nullptr;
    QLabel* emptyMessage_ = nullptr;
    QLabel* draftReply_ = nullptr;
    QLabel* status_ = nullptr;
    QFrame* approvalCard_ = nullptr;
    QLabel* approvalTitle_ = nullptr;
    QLabel* approvalDetail_ = nullptr;
    QCheckBox* approvalRetainReadArtifact_ = nullptr;
    QWidget* planReviewHost_ = nullptr;
    QPointer<QFrame> planReviewPanel_;
    std::optional<PlanReviewView> planReview_;
    UserQuestionCard* questionCard_ = nullptr;
    QFrame* composerFrame_ = nullptr;
    QPlainTextEdit* prompt_ = nullptr;
    ComposerMenu* composerMenu_ = nullptr;
    QLabel* material_ = nullptr;
    QLabel* reviewScope_ = nullptr;
    QLabel* skillScope_ = nullptr;
    QPushButton* removeMaterial_ = nullptr;
    QPushButton* addMaterial_ = nullptr;
    QPushButton* addImage_ = nullptr;
    QCheckBox* upload_ = nullptr;
    QComboBox* mode_ = nullptr;
    QComboBox* preset_ = nullptr;
    QPushButton* workflowLauncher_ = nullptr;
    QPointer<QDialog> workflowForm_;
    QPointer<QMenu> workflowMenu_;
    QVector<loom_ai::ports::WorkflowTemplateDefinition> workflowTemplates_;
    QHash<QString, QVector<loom_ai::ports::WorkflowTextField>> workflowFormDrafts_;
    QPushButton* workflowSchedulesButton_ = nullptr;
    QPointer<QPushButton> workflowScheduleAction_;
    QPointer<QDialog> workflowScheduleEditor_, workflowScheduleApproval_, workflowSchedulesDialog_;
    QPointer<QListWidget> workflowScheduleRows_;
    QPointer<QPushButton> workflowScheduleRevoke_;
    bool workflowScheduleManage_ = false, workflowScheduleOnce_ = false, workflowScheduleRecurring_ = false;
    struct WorkflowDisclosure {
        loom_ai::ports::WorkflowStatus status;
        bool open;
    };
    QHash<QString, WorkflowDisclosure> workflowDisclosures_;
    struct WorkflowControl {
        QPointer<QPushButton> button;
        loom_ai::ports::WorkflowRunIdentity identity;
        bool resume;
    };
    QVector<WorkflowControl> workflowControls_;
    QPushButton* model_ = nullptr;
    QPushButton* send_ = nullptr;
    QPushButton* stop_ = nullptr;
    QString activeId_;
    QHash<QString, ComposerDraft> drafts_;
    struct Submitted {
        QString id;
        quint64 revision;
        bool keptMaterial;
        HistoryExcerpt excerpt;
        WorkspaceFileDraft file;
        WorkspaceReviewScope review;
        QVector<loom_ai::ports::AgentPreset> skills;
        loom_ai::ports::WorkspaceSearchScope search;
        bool lockAttachmentApproval = false;
        QVector<WorkspaceDirectoryReference> directories;
        std::optional<HistoryImageReference> historyImage;
        std::optional<WorkspaceReadArtifactExcerpt> readArtifact;
        quint64 historyAttachmentChosenAt = 0;
        bool historyAttachmentApprovalRevoked = false;
        QString searchSkillGeneration;
    };
    QHash<QString, Submitted> submissions_;
    QVector<loom_ai::ports::AgentPreset> routingSkills_;
    QVector<Message> messages_;
    QString transcriptSession_;
    Approval approval_;
    QString pressedApproval_;
    ModelSettings modelSettings_;
    bool running_ = false;
    bool stopping_ = false;
    bool agentAvailable_ = false;
    bool historyRequired_ = false;
    bool historyChoiceAllowed_ = false;
    bool historyLoading_ = false;
};

} // namespace loom::ai::ui
