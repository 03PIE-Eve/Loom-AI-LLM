#pragma once
#include "history_lane.hpp"
#include "goal_connection.hpp"
#include "plan_review_connection.hpp"
#include "user_question_connection.hpp"
#include "workflow_template_connection.hpp"
#include "team_text_connection.hpp"
#include "team_text_board_connection.hpp"
#include "workspace_files_connection.hpp"
#include "workspace_browser_connection.hpp"
#include "workspace_review_connection.hpp"
#include "workspace_media_connection.hpp"
#include "workspace_search_connection.hpp"
#include "reminder_controller.hpp"
#include "scheduled_workflow_connection.hpp"
#include "catalog.hpp"
#include "catalog_order.hpp"
#include "model_dispatch.hpp"
#include "preset_connection.hpp"
#include "summary_controller.hpp"
#include "workbench_view.hpp"
#include <plugin_runtime/qt/scheduler.hpp>
#include <QElapsedTimer>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <optional>
#include <string>

namespace loom_ai {
class SessionController final : public QObject {
public:
    explicit SessionController(QString directory, std::shared_ptr<ModelDispatch> model = {},
                               QString historyChoice = {}, QString historyProfile = {});
    std::unique_ptr<QWidget> createPage();
    void bindTo(plugin_runtime::CancellationToken token);
    void setDiagnosticOutput(std::function<void(std::string)> output);
    void attachAgent(plugin_runtime::ServiceRef<ports::AgentPort> agent, plugin_runtime::CancellationToken token);
    void detachAgent();
    ReminderController& reminders() { return reminders_; }
    ScheduledWorkflowConnection& scheduledWorkflows() { return schedules_; }
    WorkspaceReviewConnection& fileReview() { return fileReview_; }
    WorkspaceFilesConnection& files() { return files_; }
    WorkspaceBrowserConnection& fileBrowser() { return fileBrowser_; }
    WorkspaceMediaConnection& fileMedia() { return fileMedia_; }
    GoalConnection& goalAgent() { return goalAgent_; }
    PlanReviewConnection& planReviews() { return planReviews_; }
    UserQuestionConnection& userQuestions() { return userQuestions_; }
    WorkflowTemplateConnection& workflows() { return workflows_; }
    TeamTextConnection& teamText() { return teamText_; }
    TeamTextBoardConnection& teamBoard() { return teamBoard_; }
    WorkspaceSearchConnection& fileSearch() { return fileSearch_; }
    std::shared_ptr<ModelDispatch> model() const { return model_; }
    std::shared_ptr<PresetConnection> presets() const { return presets_; }
    plugin_runtime::Task<void> stop();

private:
    friend class GoalConnection;
    friend class PlanReviewConnection;
    friend class UserQuestionConnection;
    friend class WorkflowTemplateConnection;
    friend class TeamTextConnection;
    friend class ScheduledWorkflowConnection;
    using View = loom::ai::ui::WorkbenchView;
    using Settings = loom::ai::ui::ModelSettings;
    struct Run;
    struct SearchJump { QString conversation, run; bool answer = false; };
    struct TitleJob { QString workspace; plugin_runtime::CancellationSource stop; };
    void openDirectory(const QString& directory, bool remember = false);
    void load(const QString& conversation);
    void catalog(const CatalogCommand& command);
    void bindCatalog(View* page);
    void setSessionCatalogLayout(const QString& mode, QStringList collapsed);
    void requestSessionOrder(const QString& mode);
    void reorderSession(const QString& source, const QString& target, bool before);
    bool saveCatalogOrder(SessionCatalogOrder order);
    void selectWorkspace(std::optional<QString> workspace);
    void searchHistory(const QString& request, const QString& text);
    void cancelHistorySearch();
    void setIndexedHistorySearch(bool enabled);
    void openSearchHit(const QString& conversation, const QString& run, bool answer);
    void openWorkspaceSearchArtifact(const QString& conversation, const QString& run);
    void openWorkspaceReadArtifact(const QString& conversation, const QString& run);
    void resolveWorkspaceReadExcerpt(std::shared_ptr<Run>, const QString& path, bool upload);
    void openDelegatedReview(const QString& conversation, const QString& run, const QString& child);
    void openTeamResult(const QString& conversation, const QString& run, const QString& child);
    void pollTeamBoard();
    void openHistoryImage(const QString& conversation, const QString& run);
    bool historyImageSourceCurrent(const loom::ai::ui::HistoryImageReference&) const;
    bool historyAttachmentAdmissionCurrent(const Run&, bool checkDraft = true) const;
    void revokeHistoryAttachmentReferences(const QString& conversation = {}, const QString& workspace = {});
    void invalidateHistoryAttachmentApproval();
    void openConversationDiagnostics(const QString& conversation, const QString& request);
    void publishRunDiagnostic(const HistoryAdmission&, std::optional<HistoryOutcome> outcome = {});
    void bindWorkflowSchedules(View*);
    bool workflowScheduleViewCurrent(const QString& conversation, const QString& workspace) const;
    void renderWorkflowSchedules(const QVector<HistoryTemplateSchedule>&);
    bool workflowBusyFor(const QString& id) const { return workflows_.busyFor(id) || teamText_.busyFor(id); }
    void requestDirectoryCandidates(quint64 request, const QString& workspace, const ports::WorkspaceRoot& root,
                                    const QString& relativeParent);
    void cancelDirectoryCandidates();
    void retry(const QString& taskId);
    void render();
    void showError(const QString& message);
    void saveSettings(QString provider, QString model, QString endpoint, const QString& key, bool clearKey,
                      bool imageInputEnabled, bool autoCompactContext, bool autoTitle);
    void requestConversationTitle(const HistoryAdmission&, const QString& model, const QString& endpoint);
    void storeConversationTitle(const HistoryAdmission&, const QString& model, const QString& endpoint,
                                QString title, plugin_runtime::CancellationToken stop = {});
    void submit(const QString& text, const QString& path, bool upload, bool agentMode, const QString& submissionId,
                const QString& presetId, bool image = false, const QByteArray& sourceSha256 = {});
    void admit(std::shared_ptr<Run> run, const QString& path, bool upload, const QString& retryTask = {});
    void verifyDirectoryReferences(std::shared_ptr<Run>, const QString& path, bool upload, int index = 0);
    void prepareAdmission(std::shared_ptr<Run>, const QString& path, bool upload, const QString& retryTask);
    bool directoryReferencesCurrent(const Run&) const;
    void revokeDirectoryReferences(const QString& conversation, const QString& workspace = {});
    static void captureAdmissionInput(HistoryStore&, Run&, const QString& path, bool upload);
    bool compactionCurrent(const Run&) const;
    void startCompaction(const std::shared_ptr<Run>&, QVector<ContextSummaryTurn>);
    void pollCompaction(const std::shared_ptr<Run>&);
    void commitAdmission(std::shared_ptr<Run> run, const QString& path, bool upload, const QString& retryTask);
    void rejectAdmission(const QString& before, const QString& token, const QString& reason);
    void dispatch(std::shared_ptr<Run> run, QVector<HistoryTurn> history);
    bool startScheduledWorkflow(const HistoryScheduledWorkflowAdmission&, qint64 expiresAtUtcMs, bool recurring);
    HistoryMaterial scheduledWorkflowSnapshot(const QString& path, const QString& endpoint) const;
    bool hasScheduledWorkflowRun(const QString& conversation, const QString& run) const;
    void cancelScheduledWorkflowRun(const QString& conversation, const QString& run);
    bool scheduledWorkflowCurrent(const Run&) const;
    void cancelSelected();
    void cancelReviewFor(const QString& conversation);
    void revokeWorkspaceSearch(const QString& workspace = {}, const QString& conversation = {});
    bool workspaceSearchCurrent(const Run&) const;
    void revokeQuestionScope(const QString& conversation, const QString& workspace = {});
    void poll();
    void update(const std::shared_ptr<Run>& run, const ports::PublicUpdate& update);
    void persistUpdate(const std::shared_ptr<Run>& run, ports::PublicUpdate event);
    void decide(const QString& action, bool allow, bool retainOriginal = false);
    void dispatchDecision(const std::shared_ptr<Run>&, const QString& action, bool allow, bool retainOriginal = false);
    void finish(const std::shared_ptr<Run>& run);
    void settle(const std::shared_ptr<Run>& run, HistoryOutcome outcome, QString text, ModelUsage usage,
                std::shared_ptr<ports::WorkspaceReviewReport> report);
    QString directory_, historyChoice_, historyProfile_;
    QString selected_;
    QString lastError_;
    Settings settings_;
    CatalogFilter filter_;
    QString sessionCatalogMode_ = QStringLiteral("flat");
    QStringList collapsedWorkspaces_;
    SessionCatalogOrder catalogOrder_;
    quint64 catalogOrderRequest_ = 0;
    quint64 catalogOrderScope_ = 0;
    QString draftPreset_;
    QString selectedPreset_;
    QString selectedTitle_, selectedWorkspaceId_;
    ConversationStatistics statistics_;
    std::function<void(std::string)> diagnosticOutput_;
    bool open_ = false;
    bool opening_ = false;
    bool historyReady_ = false;
    bool stopping_ = false;
    bool closingLane_ = false;
    bool indexedHistorySearch_ = false;
    quint64 refresh_ = 0;
    quint64 searchGeneration_ = 0;
    plugin_runtime::CancellationSource historySearchStop_;
    plugin_runtime::CancellationSource directoryCandidatesStop_;
    quint64 imagePreviewGeneration_ = 0;
    quint64 historyAttachmentRouteRevision_ = 0;
    quint64 readArtifactPreviewGeneration_ = 0;
    quint64 teamResultRequest_ = 0;
    quint64 titlePolicyGeneration_ = 0;
    std::optional<SearchJump> jump_;
    QPointer<View> page_;
    QVector<HistoryWorkspace> workspaces_;
    QVector<HistorySearchHit> searchHits_;
    QVector<HistoryConversation> conversations_;
    QVector<HistoryTurn> turns_;
    QVector<HistoryDelegatedReview> delegatedReviews_;
    std::optional<HistoryTeamBoardRun> activeTeamBoard_, openedTeamBoard_;
    QVector<loom::ai::ui::Message> transcript_;
    QHash<QString, std::shared_ptr<Run>> runs_;
    QHash<QString, std::shared_ptr<Run>> admitting_;
    QHash<QString, TitleJob> titleJobs_;
    HistoryLane lane_;
    ReminderController reminders_;
    ScheduledWorkflowConnection schedules_;
    WorkspaceFilesConnection files_;
    WorkspaceBrowserConnection fileBrowser_;
    WorkspaceSearchConnection fileSearch_;
    QString observedLiteralGeneration_;
    QStringList observedSearchPresets_;
    QElapsedTimer searchPresetPoll_;
    bool observeSearchPresets_ = false;
    WorkspaceMediaConnection fileMedia_;
    WorkspaceReviewConnection fileReview_;
    SummaryController summaries_;
    std::shared_ptr<ModelDispatch> model_;
    GoalConnection goalAgent_;
    PlanReviewConnection planReviews_;
    UserQuestionConnection userQuestions_;
    WorkflowTemplateConnection workflows_;
    TeamTextConnection teamText_;
    TeamTextBoardConnection teamBoard_;
    std::shared_ptr<PresetConnection> presets_;
    std::shared_ptr<plugin_runtime::qt::QtScheduler> scheduler_;
    std::optional<plugin_runtime::ServiceRef<ports::AgentPort>> agent_;
    plugin_runtime::CancellationToken agentLifetime_, lifetime_;
    QTimer timer_;
    plugin_runtime::Promise<void> stopped_;
};
}
