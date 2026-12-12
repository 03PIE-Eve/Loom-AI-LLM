#include "session_controller.hpp"
#include "workspace_directory_reference.hpp"
#include "context_compaction.hpp"
#include "history_location.hpp"
#include "local_data_uninstall.hpp"
#include "../image_input_limits.hpp"
#include "../skill_scope.hpp"
#include "transcript.hpp"
#include "send_scope.hpp"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonDocument>
#include <QPainter>
#include <QSettings>
#include <QTextCodec>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <future>
#include <stdexcept>

namespace loom_ai {
namespace ui = loom::ai::ui;
namespace pr = plugin_runtime;
namespace {
constexpr qint64 materialLimit = 4 * 1024 * 1024;
constexpr auto reviewedPlanPreset = "plan-review";

QStringList workspaceSearchPresetIds(const QVector<ports::AgentPreset>& presets)
{
    QStringList ids;
    for (const auto& preset : presets)
        if (usesWorkspaceSearch(preset.id)) ids.append(preset.id);
    return ids;
}
HistoryMaterial snapshotBytes(const QString& name, QByteArray bytes, bool allowed, const QString& endpoint)
{
    if (bytes.size() > materialLimit) throw std::runtime_error("Cannot read this material (4 MiB limit).");
    QTextCodec::ConverterState state;
    const auto text = QTextCodec::codecForName("UTF-8")->toUnicode(bytes.constData(), bytes.size(), &state);
    if (state.invalidChars || state.remainingChars || text.contains(QChar::Null))
        throw std::runtime_error("Select a UTF-8 text or Markdown file.");
    return {name, std::move(bytes), allowed, allowed ? endpoint : QString{}, {}, {}};
}

HistoryMaterial snapshot(const QString& path, bool allowed, const QString& endpoint)
{
    QFile file(path);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot open the selected material.");
    auto bytes = file.read(materialLimit + 1);
    if (file.error() != QFile::NoError) throw std::runtime_error("Cannot read this material.");
    return snapshotBytes(QFileInfo(file).fileName(), std::move(bytes), allowed, endpoint);
}

HistoryImage snapshotImage(const QString& path, const QByteArray& sourceSha256)
{
    QFile file(path);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot open the selected image.");
    auto bytes = file.read(maxModelImageBytes + 1);
    if (file.error() != QFile::NoError || bytes.isEmpty() || bytes.size() > maxModelImageBytes)
        throw std::runtime_error("Select an image of at most 4 MiB.");
    if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) != sourceSha256)
        throw std::runtime_error("The selected image changed. Select it again before sending.");

    const QByteArray format = bytes.startsWith(QByteArray::fromHex("89504e470d0a1a0a")) ? QByteArray("png") :
                              bytes.startsWith(QByteArray::fromHex("ffd8ff")) ? QByteArray("jpeg") : QByteArray{};
    if (format.isEmpty()) throw std::runtime_error("Select a PNG or JPEG image.");
    QBuffer source(&bytes);
    source.open(QIODevice::ReadOnly);
    QImageReader reader(&source, format);
    reader.setAutoTransform(true);
    const auto size = reader.size();
    if (!size.isValid() || size.isEmpty() || size.width() > maxModelImageSide || size.height() > maxModelImageSide ||
        qint64(size.width()) * size.height() > maxModelImagePixels)
        throw std::runtime_error("Select an image no larger than 4096 pixels per side and 8,388,608 pixels in total.");
    const auto decoded = reader.read();
    if (decoded.isNull()) throw std::runtime_error("Cannot decode this image.");

    // Copy the oriented pixels into a fresh image so comments, EXIF and other source metadata never leave Loom.
    QImage pixels(decoded.size(), format == "png" ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    if (pixels.isNull()) throw std::runtime_error("Cannot allocate the selected image.");
    QPainter painter(&pixels);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.drawImage(0, 0, decoded);
    painter.end();
    QByteArray image;
    QBuffer target(&image);
    target.open(QIODevice::WriteOnly);
    QImageWriter writer(&target, format);
    if (format == "jpeg") writer.setQuality(90);
    if (!writer.write(pixels) || image.isEmpty() || image.size() > maxModelImageBytes)
        throw std::runtime_error("Cannot prepare this image within the 4 MiB limit.");
    return {QFileInfo(file).fileName(), std::move(image), format == "png" ? QStringLiteral("image/png") : QStringLiteral("image/jpeg"), {}};
}

QString prefsFile(const QString& directory) { return QDir(directory).filePath("models.ini"); }
bool usesEndpoint(const ui::ModelSettings& settings) { return settings.provider == "vllm"; }
bool imageRoute(const ui::ModelSettings& settings)
{
    return usesEndpoint(settings) && settings.imageInputEnabled && !settings.model.trimmed().isEmpty() &&
           isLocalModelEndpoint(QUrl(settings.endpoint));
}
bool imageRouteMatches(const ui::ModelSettings& settings, const HistorySubmission& request)
{
    return imageRoute(settings) && request.provider == settings.provider && request.model == settings.model &&
           request.endpoint == settings.endpoint && request.mode == "direct";
}

bool standardLocalChatRoute(const ui::ModelSettings& settings)
{
    const QUrl endpoint(settings.endpoint);
    return usesEndpoint(settings) && !settings.model.trimmed().isEmpty() && isLocalModelEndpoint(endpoint) &&
        endpoint.path(QUrl::FullyEncoded) == QStringLiteral("/v1/chat/completions");
}

}

struct SessionController::Run {
    HistoryAdmission admission;
    HistorySubmission input;
    Settings settings;
    QString presetId;
    SkillRoutingAdmission routing;
    QString routedToken;
    ui::WorkspaceFileDraft file;
    QVector<ui::WorkspaceDirectoryReference> directories;
    QPointer<View> directoryPage;
    pr::CancellationToken directoryScope;
    std::optional<ui::HistoryImageReference> historyImage;
    std::optional<ui::WorkspaceReadArtifactExcerpt> readExcerpt;
    std::optional<HistoryWorkspaceReadReference> readExcerptSource;
    QPointer<View> historyAttachmentPage;
    pr::CancellationToken readArtifactLifetime;
    QByteArray workspaceBytes;
    WorkspaceReviewConnection::Job review;
    QString planReviewWorkspace;
    quint64 planReviewGeneration = 0;
    pr::CancellationToken planReviewLifetime;
    std::optional<ports::PlanReviewScope> planReviewScope;
    std::shared_ptr<ports::PlanReviewDraft> planReviewDraft;
    QString questionWorkspace;
    quint64 questionGeneration = 0;
    pr::CancellationToken questionLifetime;
    std::optional<HistoryUserQuestion> questionRecord;
    ports::WorkspaceSearchScope searchScope;
    pr::CancellationToken searchFilesBinding, searchBinding, searchAgentBinding;
    QString searchToolGeneration;
    pr::CancellationToken searchToolBinding;
    std::optional<pr::CancellationToken> searchPatternBinding, searchReadBinding;
    QString searchMetadata;
    std::optional<HistoryWorkspaceSearchReference> searchArtifact;
    std::optional<RetainedWorkspaceRead> retainedRead;
    CatalogFilter originFilter;
    ModelDispatch::WorkflowTask workflow;
    qint64 scheduledExpiry = 0;
    quint64 scheduledBinding = 0;
    bool scheduledRecurring = false;
    bool acceptsMaterials = true;
    bool attachesImage = false;
    bool includeHistoryConfirmed = false;
    bool inputCaptured = false;
    bool preparingBudget = false;
    quint64 titlePolicyGeneration = 0;
    QPointer<View> compactionPage;
    QString compactionWorkspace;
    QByteArray imageSourceSha256;
    QVector<ModelMessage> previous;
    std::optional<std::future<ContextCompactionResult>> compaction;
    std::optional<HistorySummaryUpdate> summaryUpdate;
    ModelUsage summaryUsage;
    pr::CancellationSource stop;
    QString draft;
    ui::Approval approval;
    QHash<QString, QString> approvalScopes;
    std::optional<ports::Task> pending;
    std::shared_ptr<ports::AgentReply> answer = std::make_shared<ports::AgentReply>();
    std::shared_ptr<ports::ModelReply> direct = std::make_shared<ports::ModelReply>();
    bool settling = false;
};

SessionController::SessionController(QString directory, std::shared_ptr<ModelDispatch> model,
                                     QString historyChoice, QString historyProfile)
    : historyChoice_(std::move(historyChoice)), historyProfile_(std::move(historyProfile)),
      reminders_(lane_), schedules_(*this),
      files_([this] { render(); }, [this](HistoryWorkspace expected, ports::WorkspaceRoot root) {
          if (stopping_ || !open_) return;
          fileReview_.invalidate(expected.id);
          revokeWorkspaceSearch(expected.id);
          revokeHistoryAttachmentReferences({}, expected.id);
          const bool changed = expected.rootPath != root.path || expected.rootIdentity != root.identity;
          const auto scopeChanged = changed ? goalAgent_.holdSearchScopeChange(expected.id) : std::function<void(bool)>{};
          lane_.post([this, expected, root, scopeChanged](HistoryLane::Storage& db) {
              db->changeWorkspaceRoot(expected, root.path, root.identity);
              return [this, scopeChanged] {
                  if (scopeChanged) scopeChanged(true);
                  load(selected_);
              };
          }, [this, scopeChanged](const QString& reason) {
              if (scopeChanged) scopeChanged(false);
              showError(reason);
              load(selected_);
          });
      }, [this](QString error) { showError(error); }),
      fileSearch_([this] {
          if (page_ && !fileSearch_.artifactAvailable()) page_->dismissWorkspaceSearchArtifact();
          if (page_ && !fileSearch_.readArtifactAvailable()) page_->dismissWorkspaceReadArtifact();
          render();
      }), fileMedia_([this] { render(); }), fileReview_([this] { render(); }),
      summaries_(lane_, [this](const QString& id) { if (selected_ == id) { historyReady_ = false; render(); } },
                 [this](const QString& id) { if (selected_ == id) load(id); },
                 [this](const QString& reason) { showError(reason); }),
      model_(model ? std::move(model) : std::make_shared<ModelDispatch>()),
      goalAgent_(*this),
      planReviews_(*this),
      userQuestions_(*this),
      workflows_(*this),
      teamText_(*this),
      presets_(std::make_shared<PresetConnection>([this] { render(); })),
      scheduler_(std::make_shared<pr::qt::QtScheduler>(this))
{
    reminders_.setModel(model_);
    schedules_.setTemplateCallbacks({
        [this](const QString& id) { return workflows_.offersSchedule(id); },
        [this](HistoryWorkflow run) { return workflows_.startScheduled(std::move(run)); },
        [this](const ports::WorkflowRunIdentity& identity) { workflows_.revokeScheduled(identity); },
        [this](const QVector<HistoryTemplateSchedule>& rows) { renderWorkflowSchedules(rows); }
    });
    timer_.setInterval(20);
    connect(&timer_, &QTimer::timeout, this, [this] { poll(); });
    if (!directory.isEmpty()) openDirectory(directory);
}

void SessionController::bindTo(pr::CancellationToken token)
{
    lifetime_ = token;
    timer_.start();
}

void SessionController::setDiagnosticOutput(std::function<void(std::string)> output)
{
    diagnosticOutput_ = std::move(output);
}

void SessionController::publishRunDiagnostic(const HistoryAdmission& admission, std::optional<HistoryOutcome> outcome)
{
    if (!diagnosticOutput_ || admission.diagnosticCode.isEmpty() || admission.replayed) return;
    const char* state = "started";
    if (outcome) {
        switch (*outcome) {
        case HistoryOutcome::Completed: state = "completed"; break;
        case HistoryOutcome::Cancelled: state = "cancelled"; break;
        case HistoryOutcome::Failed: state = "failed"; break;
        }
    }
    diagnosticOutput_("AI run " + admission.diagnosticCode.toStdString() + " " + state);
}

std::unique_ptr<QWidget> SessionController::createPage()
{
    teamBoard_.select({}, false, {});
    openedTeamBoard_.reset();
    cancelHistorySearch();
    cancelDirectoryCandidates();
    if (page_) page_->closeHistorySearch();
    revokeHistoryAttachmentReferences();
    for (const auto& run : admitting_)
        if (run->preparingBudget || !run->directories.isEmpty()) run->stop.requestCancel();
    auto view = std::make_unique<View>();
    page_ = view.get();
    view->invalidateHistoryImageApproval(historyAttachmentRouteRevision_);
    view->invalidateWorkspaceReadArtifactApproval(historyAttachmentRouteRevision_);
    connect(view.get(), &QObject::destroyed, this, [this] {
        if (!page_) {
            cancelHistorySearch();
            cancelDirectoryCandidates();
            revokeHistoryAttachmentReferences();
        }
        for (const auto& run : admitting_)
            if ((run->preparingBudget && run->compactionPage.isNull()) ||
                (!run->directories.isEmpty() && run->directoryPage.isNull())) run->stop.requestCancel();
    });
    goalAgent_.bind(*view);
    view->setCatalogFilter(filter_.title, filter_.archived);
    view->setIndexedHistorySearch(indexedHistorySearch_);
    view->setSessionCatalogLayout(sessionCatalogMode_, collapsedWorkspaces_);
    view->setSessionOrderMode(catalogOrder_.mode());
    summaries_.bind(page_);
    connect(page_, &View::openHistoryRequested, this, [this] {
        if (!page_ || opening_ || stopping_) return;
        auto dir = QFileDialog::getExistingDirectory(page_, tr("选择会话历史目录"), directory_);
        if (dir.isEmpty() || stopping_) return;
        if (!open_) {
            openDirectory(dir, !historyChoice_.isEmpty());
        } else if (!historyChoice_.isEmpty()) {
            showError(saveHistoryLocation(historyChoice_, dir)
                ? tr("重启 Loom 后将打开所选任务历史。")
                : tr("无法保存任务历史目录。请检查本地数据目录权限。"));
        }
    });
    bindCatalog(page_);
    reminders_.bind(page_);
    schedules_.bind(*view);
    files_.bind(page_->fileBrowser());
    connect(view.get(), &View::directoryCandidatesRequested, this,
        [this, owner = view.get()](quint64 request, const QString& workspace, const ports::WorkspaceRoot& root, const QString& parent) {
            if (page_ == owner) requestDirectoryCandidates(request, workspace, root, parent);
        });
    connect(view.get(), &View::directoryCandidatesCancelled, this, [this, owner = view.get()] {
        if (page_ == owner) cancelDirectoryCandidates();
    });
    fileSearch_.bind(page_->fileBrowser());
    fileMedia_.bind(page_->fileBrowser());
    connect(page_, &View::workspaceRootRequested, this, [this](const QString& workspace, const QString& path) {
        if (workspace.isEmpty() || stopping_) return;
        for (const auto& run : admitting_)
            if (run->preparingBudget && run->file.workspace == workspace) run->stop.requestCancel();
        files_.requestRoot(workspace, path);
        fileReview_.invalidate(workspace);
        revokeWorkspaceSearch(workspace);
        render();
    });
    connect(page_, &View::workspaceBrowserSelectionInvalidated, this, [this] {
        if (files_.cancelRootSelection()) QTimer::singleShot(0, this, [this] { render(); });
    });
    fileBrowser_.bind(page_);
    connect(page_, &View::workspaceReviewRequested, this, [this](const QString& conversation, const QString& run) {
        if (!page_ || conversation != selected_ || !historyReady_) return;
        for (const auto& message : transcript_) if (message.runId == run && !message.workspaceReview.isEmpty()) {
            page_->openWorkspaceReview(message.workspaceReview, fileReview_.find(run)); return;
        }
    });
    connect(page_, &View::workspaceSearchArtifactRequested, this, &SessionController::openWorkspaceSearchArtifact);
    connect(page_, &View::workspaceReadArtifactRequested, this, &SessionController::openWorkspaceReadArtifact);
    connect(view.get(), &View::delegatedReviewRequested, this,
        [this, owner = view.get()](const QString& conversation, const QString& run, const QString& child) {
            if (page_ == owner) openDelegatedReview(conversation, run, child);
        });
    connect(page_, &View::historyImageRequested, this, &SessionController::openHistoryImage);
    connect(view.get(), &View::historyImageSendRequested, this,
        [this, owner = view.get()](const QString& prompt, bool approved, const QString& submissionId) {
            if (page_ == owner) submit(prompt, {}, approved, false, submissionId, {}, true);
        });
    connect(view.get(), &View::historyImageApprovalRevoked, this, [this, owner = view.get()](const QString& conversation) {
        if (page_ == owner && !conversation.isEmpty()) revokeHistoryAttachmentReferences(conversation);
    });
    connect(view.get(), &View::workspaceReadArtifactSendRequested, this,
        [this, owner = view.get()](const QString& prompt, bool approved, const QString& submissionId) {
            if (page_ == owner && page_->submittedWorkspaceReadArtifact(selected_, submissionId))
                submit(prompt, {}, approved, false, submissionId, {});
        });
    connect(view.get(), &View::workspaceReadArtifactApprovalRevoked, this, [this, owner = view.get()](const QString& conversation) {
        if (page_ == owner && !conversation.isEmpty()) revokeHistoryAttachmentReferences(conversation);
    });
    connect(page_, &View::conversationDiagnosticsRequested, this, &SessionController::openConversationDiagnostics);
    connect(page_, &View::retryRequested, this, &SessionController::retry);
    connect(view.get(), &View::planReviewDecisionRequested, this,
        [this, owner = view.get()](const QString& run, const QByteArray& digest, ports::PlanReviewChoice choice) {
            if (page_ == owner) planReviews_.decide(run, digest, choice);
        });
    connect(view.get(), &View::userQuestionSubmitted, this,
        [this, owner = view.get()](const QString& run, const ports::UserQuestionSubmission& submission) {
            if (page_ == owner) userQuestions_.submit(run, submission);
        });
    connect(view.get(), &View::userQuestionCancelled, this,
        [this, owner = view.get()](const QString& run, const QByteArray& digest) {
            if (page_ == owner) userQuestions_.cancel(run, digest);
        });
    connect(view.get(), &View::workflowRequested, this,
        [this, owner = view.get()](const QString& id, const QVector<ports::WorkflowTextField>& fields) {
            if (page_ == owner) workflows_.start(id, fields);
        });
    connect(view.get(), &View::workflowResumeRequested, this,
        [this, owner = view.get()](const ports::WorkflowRunIdentity& identity) {
            if (page_ == owner) workflows_.resume(identity);
        });
    connect(view.get(), &View::workflowCancelRequested, this,
        [this, owner = view.get()](const ports::WorkflowRunIdentity& identity) {
            if (page_ == owner) workflows_.cancel(identity);
        });
    bindWorkflowSchedules(view.get());
    connect(page_, &View::planStepCheckRequested, this,
            [this](const QString& conversation, const QString& id, const QString& step, bool checked) {
        if (stopping_ || !open_ || conversation.isEmpty() || selected_ != conversation) return;
        lane_.post([this, conversation, id, step, checked](HistoryLane::Storage& db) {
            db->setPlanStepChecked(conversation, id, step, checked);
            return [this, conversation] { if (selected_ == conversation) load(conversation); };
        }, [this, conversation](const QString& reason) {
            if (selected_ == conversation) { showError(reason); load(conversation); }
        });
    });
    connect(page_, &View::presetRequested, this, [this](const QString& conversation, const QString& preset) {
        if (stopping_ || conversation != selected_) return;
        if (conversation.isEmpty()) { draftPreset_ = preset; render(); return; }
        lane_.post([this, conversation, preset](HistoryLane::Storage& db) {
            db->setPreferredPreset(conversation, preset);
            return [this, conversation, preset] {
                if (selected_ == conversation) { selectedPreset_ = preset; render(); }
            };
        }, [this](const QString& error) { showError(error); });
    });
    connect(page_, &View::sendRequested, this,
        [this](const QString& text, const QString& path, bool upload, bool agentMode, const QString& id, const QString& preset) {
            submit(text, path, upload, agentMode, id, preset);
        });
    connect(page_, &View::imageSendRequested, this,
        [this](const QString& text, const QString& path, bool approved, const QString& id, const QByteArray& sourceSha256) {
            submit(text, path, approved, false, id, {}, true, sourceSha256);
        });
    connect(page_, &View::stopRequested, this, &SessionController::cancelSelected);
    connect(page_, &View::modelSettingsRequested, this, &SessionController::saveSettings);
    connect(page_, &View::approvalRequested, this, [this](const QString& action, bool allow) { decide(action, allow); });
    connect(page_, &View::workspaceReadApprovalRequested, this, &SessionController::decide);
    render();
    return view;
}

void SessionController::openWorkspaceSearchArtifact(const QString& conversation, const QString& run)
{
    if (!page_ || stopping_ || !historyReady_ || conversation.isEmpty() || conversation != selected_) return;
    const auto page = page_;
    const auto refresh = refresh_;
    lane_.post([this, page, conversation, run, refresh](HistoryLane::Storage& db) {
        const auto record = db ? db->workspaceSearchRecord(conversation, run) : std::nullopt;
        return [this, page, conversation, refresh, record] {
            if (!record || !page || page != page_ || stopping_ || !historyReady_ ||
                refresh != refresh_ || conversation != selected_) return;
            std::optional<ports::WorkspaceSearchArtifact> artifact;
            if (record->artifact && !files_.changingRoot(selectedWorkspaceId_)) {
                artifact = fileSearch_.openArtifact(record->artifact->key);
                if (artifact && artifact->sha256 != record->artifact->sha256) artifact.reset();
            }
            page->showWorkspaceSearchArtifact(conversation, record->metadata, artifact);
        };
    }, [this, page, conversation](const QString& reason) {
        if (page && page == page_ && conversation == selected_) showError(reason);
    });
}

void SessionController::openWorkspaceReadArtifact(const QString& conversation, const QString& run)
{
    if (!page_ || stopping_ || !historyReady_ || conversation.isEmpty() || conversation != selected_ ||
        selectedWorkspaceId_.isEmpty() || !fileSearch_.readArtifactAvailable()) return;
    const auto turn = std::find_if(turns_.cbegin(), turns_.cend(), [&](const auto& entry) {
        return entry.runId == run && entry.hasWorkspaceReadArtifact;
    });
    if (turn == turns_.cend()) return;
    const auto workspace = selectedWorkspaceId_;
    const auto archived = filter_.archived;
    const auto current = [this, page = page_, conversation, workspace, archived, refresh = refresh_,
                          request = ++readArtifactPreviewGeneration_, lifetime = fileSearch_.readArtifactLifetime()] {
        return page && page == page_ && !stopping_ && historyReady_ && refresh == refresh_ &&
            request == readArtifactPreviewGeneration_ && conversation == selected_ && workspace == selectedWorkspaceId_ &&
            archived == filter_.archived && !files_.changingRoot(workspace) && !lifetime.isCancellationRequested() &&
            fileSearch_.readArtifactAvailable();
    };
    lane_.post([this, conversation, run, workspace, archived, current](HistoryLane::Storage& db) {
        const auto reference = db ? db->workspaceReadArtifact(conversation, run, archived, workspace) : std::nullopt;
        return [this, conversation, run, workspace, archived, current, reference] {
            if (!current()) return;
            const auto bytes = reference ? fileSearch_.openReadArtifact(*model_, reference->key) : std::nullopt;
            if (!current()) return;
            if (!bytes) return page_->showWorkspaceReadArtifact(conversation, run, std::nullopt);
            page_->showWorkspaceReadArtifact(conversation, run,
                ui::WorkspaceReadArtifactReference{conversation, run, workspace, reference->relativeFile, reference->key.fileSha256,
                                                   archived, historyAttachmentRouteRevision_}, *bytes);
        };
    }, [this, conversation, run, current](const QString&) {
        if (current()) page_->showWorkspaceReadArtifact(conversation, run, std::nullopt);
    });
}

void SessionController::openDelegatedReview(const QString& conversation, const QString& run, const QString& child)
{
    if (!page_ || stopping_ || !historyReady_ || conversation.isEmpty() || conversation != selected_) return;
    const auto review = std::find_if(delegatedReviews_.cbegin(), delegatedReviews_.cend(), [&](const auto& current) {
        return current.runId == run && current.childId == child;
    });
    if (review != delegatedReviews_.cend()) {
        ++teamResultRequest_;
        page_->showDelegatedReview(conversation, review->runId, review->childId, review->prompt,
                                  review->report, review->model, review->copied);
        return;
    }
    openTeamResult(conversation, run, child);
}

void SessionController::openTeamResult(const QString& conversation, const QString& run, const QString& child)
{
    const auto request = ++teamResultRequest_;
    const auto workspace = selectedWorkspaceId_;
    const bool archived = filter_.archived;
    auto current = [this, view = page_, request, generation = refresh_] {
        return view && view == page_ && !stopping_ && historyReady_ && generation == refresh_ && request == teamResultRequest_;
    };
    lane_.post([this, conversation, run, child, workspace, archived, current](HistoryLane::Storage& db) {
        auto owner = db ? db->teamBoardRun(conversation, run, archived, workspace) : std::nullopt;
        using Role = ports::TeamTextRole;
        const auto role = owner && ports::teamTextChildId(owner->identity, Role::Reviewer) == child
            ? Role::Reviewer : Role::Summarizer;
        if (owner && (child.isEmpty() || ports::teamTextChildId(owner->identity, role) != child)) owner.reset();
        auto result = owner && !owner->live ? db->teamRoleResult(conversation, run, child, archived, workspace) : std::nullopt;
        return [this, conversation, run, child, current, role, owner = std::move(owner), result = std::move(result)] {
            if (!current()) return;
            if (result) {
                page_->showTeamResult(conversation, run, child, result->role, result->prompt, result->report, result->model,
                                      result->status, result->error);
            } else if (owner && owner->live) {
                page_->showTeamProgress(conversation, run, child, role, owner->prompt, owner->model);
            } else {
                return page_->rejectTeamResult(conversation, run, child);
            }
            const auto selected = page_->selectedTeamResult();
            if (selected && selected->run == run && selected->childId == child) openedTeamBoard_ = owner;
        };
    }, [this, conversation, run, child, current](const QString&) {
        if (current()) page_->rejectTeamResult(conversation, run, child);
    });
}

void SessionController::pollTeamBoard()
{
    const HistoryTeamBoardRun* target = nullptr;
    if (page_ && page_->isVisible() && historyReady_ && !stopping_) {
        const auto selected = page_->selectedTeamResult();
        if (selected && openedTeamBoard_ && openedTeamBoard_->identity.owner.runId == selected->run &&
            openedTeamBoard_->identity.owner.conversationId == selected_ && openedTeamBoard_->identity.owner.workspaceId == selectedWorkspaceId_)
            target = &*openedTeamBoard_;
        else if (!selected && activeTeamBoard_) target = &*activeTeamBoard_;
    }

    if (!target) {
        teamBoard_.select({}, false, {});
    } else {
        const auto& owner = target->identity.owner;
        teamBoard_.select(target->identity, target->live,
            [this, conversation = owner.conversationId, run = owner.runId](const auto& snapshot) {
                if (!page_) return;
                QVector<ui::TeamRoleProgress> roles;
                if (snapshot && historyReady_ && !stopping_ && selected_ == conversation) {
                    for (const auto& role : snapshot->roles)
                        roles.append(ui::TeamRoleProgress{role.child.childId, role.member.label, role.member.status});
                }
                page_->setTeamProgress(conversation, run, roles);
            });
    }
    teamBoard_.poll();
}

void SessionController::cancelDirectoryCandidates()
{
    directoryCandidatesStop_.requestCancel();
    directoryCandidatesStop_ = pr::CancellationSource{};
}

void SessionController::requestDirectoryCandidates(quint64 request, const QString& workspace, const ports::WorkspaceRoot& root,
                                                   const QString& relativeParent)
{
    cancelDirectoryCandidates();
    if (!page_ || stopping_ || !historyReady_) return;
    const auto owner = selected_.isEmpty() ? filter_.workspace.value_or(QString{}) : selectedWorkspaceId_;
    if (workspace != owner || !ui::isWorkspaceDirectoryPath(relativeParent, true)) {
        page_->setDirectoryCandidates(request, {});
        return;
    }
    const auto token = directoryCandidatesStop_.token();
    files_.listDirectory(workspace, root, relativeParent, directoryCandidatesStop_,
        [this, page = page_, request, relativeParent, token](QString error, ports::WorkspaceListing listing) {
            if (!page || page != page_ || stopping_ || token.isCancellationRequested() || !historyReady_) return;
            QStringList directories;
            if (error.isEmpty()) {
                const auto prefix = relativeParent.isEmpty() ? QString{} : relativeParent + '/';
                for (const auto& entry : listing.entries) {
                    const auto directory = prefix + entry.name;
                    if (entry.directory && !entry.name.isEmpty() && !entry.name.contains('/') && ui::isWorkspaceDirectoryPath(directory))
                        directories.append(directory);
                }
            }
            page->setDirectoryCandidates(request, directories);
        });
}

void SessionController::openHistoryImage(const QString& conversation, const QString& run)
{
    if (!page_ || stopping_ || !historyReady_ || conversation.isEmpty() || conversation != selected_) return;
    const auto turn = std::find_if(turns_.cbegin(), turns_.cend(), [&](const auto& candidate) {
        return candidate.runId == run && candidate.image.has_value();
    });
    if (turn == turns_.cend()) return;

    const auto filterWorkspace = filter_.workspace;
    auto reference = ui::HistoryImageReference{conversation, run, selectedWorkspaceId_, turn->image->name,
                                              turn->image->mimeType, turn->image->sha256, filter_.archived, historyAttachmentRouteRevision_};
    const auto request = ++imagePreviewGeneration_;
    const auto deliver = [this, page = page_, generation = refresh_, filterWorkspace, request, reference]
                         (const std::optional<HistoryImage>& image) {
        if (!page || page != page_ || stopping_ || !historyReady_ || generation != refresh_ || request != imagePreviewGeneration_ ||
            filterWorkspace != filter_.workspace || !historyImageSourceCurrent(reference)) return;
        if (image && image->name == reference.name && image->mimeType == reference.mimeType && image->sha256 == reference.sha256) {
            auto current = reference;
            current.routeRevision = historyAttachmentRouteRevision_;
            page->showHistoryImage(reference.conversation, reference.run, image->name, image->content, current);
        } else {
            page->showHistoryImage(reference.conversation, reference.run, {}, {});
        }
    };
    lane_.post([reference, deliver](HistoryLane::Storage& db) {
        auto image = db ? db->imageForPreview(reference.conversation, reference.run, reference.archived, reference.workspace) : std::nullopt;
        return [deliver, image = std::move(image)] { deliver(image); };
    }, [deliver](const QString&) { deliver(std::nullopt); });
}

bool SessionController::historyImageSourceCurrent(const ui::HistoryImageReference& reference) const
{
    return !reference.conversation.isEmpty() && reference.conversation == selected_ && reference.workspace == selectedWorkspaceId_ &&
        reference.archived == filter_.archived && std::any_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
            return turn.runId == reference.run && turn.image && turn.image->name == reference.name &&
                turn.image->mimeType == reference.mimeType && turn.image->sha256 == reference.sha256;
        });
}

bool SessionController::historyAttachmentAdmissionCurrent(const Run& run, bool checkDraft) const
{
    if (!run.historyImage && !run.readExcerpt) return true;
    if (!open_ || stopping_ || !run.historyAttachmentPage || run.historyAttachmentPage != page_ ||
        run.stop.token().isCancellationRequested() || filter_.workspace != run.originFilter.workspace) return false;
    if (run.historyImage) {
        const auto& reference = *run.historyImage;
        return !reference.archived && reference.routeRevision == historyAttachmentRouteRevision_ && historyImageSourceCurrent(reference) &&
            imageRouteMatches(settings_, run.input) &&
            (!checkDraft || page_->historyImageApprovalCurrent(reference.conversation, run.input.requestKey));
    }
    const auto& source = run.readExcerpt->source;
    return !source.archived && !filter_.archived && source.routeRevision == historyAttachmentRouteRevision_ &&
        source.conversation == selected_ && source.workspace == selectedWorkspaceId_ && !files_.changingRoot(source.workspace) &&
        fileSearch_.readArtifactAvailable() && !run.readArtifactLifetime.isCancellationRequested() &&
        usesEndpoint(settings_) && isLocalModelEndpoint(QUrl(settings_.endpoint)) &&
        settings_.provider == run.input.provider && settings_.model == run.input.model && settings_.endpoint == run.input.endpoint &&
        std::any_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) { return turn.runId == source.run && turn.hasWorkspaceReadArtifact; }) &&
        (!checkDraft || page_->workspaceReadArtifactApprovalCurrent(source.conversation, run.input.requestKey));
}

void SessionController::revokeHistoryAttachmentReferences(const QString& conversation, const QString& workspace)
{
    const auto revoke = [&](const auto& active) {
        for (const auto& run : active) {
            if ((!run->historyImage && !run->readExcerpt) || run->pending ||
                (!conversation.isEmpty() && conversation != run->input.conversationId)) continue;
            const auto& owner = run->historyImage ? run->historyImage->workspace : run->readExcerpt->source.workspace;
            if (!workspace.isEmpty() && workspace != owner) continue;
            run->stop.requestCancel();
        }
    };
    revoke(admitting_);
    revoke(runs_);
}

void SessionController::invalidateHistoryAttachmentApproval()
{
    revokeHistoryAttachmentReferences();
    ++historyAttachmentRouteRevision_;
    if (page_) {
        page_->invalidateHistoryImageApproval(historyAttachmentRouteRevision_);
        page_->invalidateWorkspaceReadArtifactApproval(historyAttachmentRouteRevision_);
    }
}

void SessionController::openConversationDiagnostics(const QString& conversation, const QString& request)
{
    if (!page_ || stopping_ || !historyReady_ || request.isEmpty() || conversation.isEmpty() || conversation != selected_) return;
    const auto filterWorkspace = filter_.workspace;
    const auto owner = selectedWorkspaceId_;
    const bool archived = filter_.archived;
    const auto deliver = [this, page = page_, generation = refresh_, conversation, request, filterWorkspace, owner, archived]
                         (const QJsonDocument& diagnostic, const QVector<QString>& codes) {
        if (!page || page != page_ || stopping_ || !historyReady_ || generation != refresh_ || conversation != selected_ ||
            filterWorkspace != filter_.workspace || owner != selectedWorkspaceId_ || archived != filter_.archived) return;
        page->showConversationDiagnostics(conversation, request, diagnostic, codes);
    };
    lane_.post([conversation, archived, owner, deliver](HistoryLane::Storage& db) {
        const auto diagnostic = db ? db->diagnostics(conversation, archived, owner) : std::nullopt;
        return [deliver, document = diagnostic ? diagnostic->toJson() : QJsonDocument{},
                codes = diagnostic ? diagnostic->correlationCodes() : QVector<QString>{}] { deliver(document, codes); };
    }, [deliver](const QString&) { deliver({}, {}); });
}

void SessionController::openDirectory(const QString& directory, bool remember)
{
    if (open_ || opening_ || stopping_ || !runs_.isEmpty() || !admitting_.isEmpty()) return;
    ++catalogOrderRequest_;
    ++catalogOrderScope_;
    cancelHistorySearch();
    for (auto& title : titleJobs_) title.stop.requestCancel();
    titleJobs_.clear();
    opening_ = true;
    lane_.post([this, directory, remember](HistoryLane::Storage& db) {
        db.reset();
        db = std::make_unique<HistoryStore>(directory);
        QSettings prefs(prefsFile(directory), QSettings::IniFormat);
        const bool indexed = prefs.value("catalog/indexedHistorySearch", false).toBool();
        const auto savedMode = prefs.value("catalog/sessionCatalogMode").toString();
        const auto catalogMode = savedMode == "workspace" || savedMode == "tree" ? savedMode : QStringLiteral("flat");
        auto collapsed = prefs.value("catalog/collapsedWorkspaces").toStringList();
        collapsed.removeDuplicates();
        collapsed.sort();
        const auto catalogOrder = SessionCatalogOrder::fromSettings(prefs.value("catalog/sessionOrdering").toByteArray());
        std::optional<QString> workspace;
        if (prefs.contains("catalog/workspace")) {
            const auto saved = prefs.value("catalog/workspace").toString();
            const auto groups = db->workspaces();
            if (saved.isEmpty() || std::any_of(groups.cbegin(), groups.cend(), [&](const auto& g) { return g.id == saved; }))
                workspace = saved;
        }
        auto conversations = db->searchConversations({}, false, workspace);
        Settings settings;
        settings.provider = prefs.value("provider", "vllm").toString();
        if (!historyProfile_.isEmpty() && !registerLlmHistoryDirectory(historyProfile_, directory))
            throw std::runtime_error("无法记录 AI 历史目录。请检查 Loom 本地配置目录是否可写。");
        settings.model = prefs.value("model", "qwen35-4b").toString();
        settings.endpoint = prefs.value("endpoint", defaultVllmEndpoint().toString()).toString();
        settings.hasApiKey = hasModelCredential(QUrl(settings.endpoint));
        settings.imageInputEnabled = usesEndpoint(settings) && !settings.model.trimmed().isEmpty() &&
            isLocalModelEndpoint(QUrl(settings.endpoint)) &&
            prefs.value("imageInputModel").toString() == settings.model &&
            prefs.value("imageInputEndpoint").toString() == settings.endpoint;
        const bool standardLocalChat = standardLocalChatRoute(settings);
        settings.autoCompactContext = standardLocalChat &&
            prefs.value("autoCompactModel").toString() == settings.model &&
            prefs.value("autoCompactEndpoint").toString() == settings.endpoint;
        settings.autoTitle = standardLocalChat && prefs.value("autoTitleModel").toString() == settings.model &&
            prefs.value("autoTitleEndpoint").toString() == settings.endpoint;
        const auto reminderScope = db->reminderScope();
        const auto scheduleScope = db->scheduledWorkflowScope();
        const auto recurringScope = db->recurringWorkflowScope();
        const auto templateScope = db->templateScheduleScope();
        const auto templateCalendarScope = db->templateScheduleScope(true);
        return [this, directory, remember, settings, conversations, workspace, indexed, catalogMode, collapsed, catalogOrder,
                reminderScope, scheduleScope, recurringScope, templateScope, templateCalendarScope] {
            opening_ = false;
            if (stopping_) return;
            open_ = true;
            directory_ = directory;
            settings_ = settings;
            conversations_ = conversations;
            filter_.workspace = workspace;
            indexedHistorySearch_ = indexed;
            sessionCatalogMode_ = catalogMode;
            collapsedWorkspaces_ = collapsed;
            catalogOrder_ = catalogOrder;
            if (page_) {
                page_->setIndexedHistorySearch(indexed);
                page_->setSessionCatalogLayout(sessionCatalogMode_, collapsedWorkspaces_);
                page_->setSessionOrderMode(catalogOrder_.mode());
            }
            reminders_.setScope(reminderScope);
            schedules_.setScope(scheduleScope, recurringScope);
            schedules_.setTemplateScopes(templateScope, templateCalendarScope);
            const auto ordered = catalogOrder_.visibleOrder(conversations, sessionCatalogMode_ == "flat");
            load(ordered.isEmpty() ? QString{} : ordered.first().id);
            if (remember && !saveHistoryLocation(historyChoice_, directory))
                showError(tr("已打开任务历史，但无法保存此目录供下次启动使用。"));
        };
    }, [this](const QString& reason) { opening_ = false; showError(reason); render(); });
}

void SessionController::saveSettings(QString provider, QString model, QString endpoint, const QString& key, bool clearKey,
                                     bool imageInputEnabled, bool autoCompactContext, bool autoTitle)
{
    if (!open_ || stopping_) return;
    if (provider != "vllm" && provider != "replay") { showError(tr("未知模型提供方")); return; }
    if (endpoint.trimmed().isEmpty()) endpoint = defaultVllmEndpoint().toString();
    QUrl url(endpoint);
    if (provider == "vllm" && (model.trimmed().isEmpty() || !isLocalModelEndpoint(url))) {
        showError(tr("请填写本地模型名称和完整的回环 HTTP 或 HTTPS 对话端点")); return;
    }
    const bool images = provider == "vllm" && imageInputEnabled;
    const bool routeChanged = settings_.provider != provider || settings_.model != model.trimmed() ||
        settings_.endpoint != url.toString() || !key.isEmpty() || clearKey;
    const bool imageRouteChanged = routeChanged || settings_.imageInputEnabled != images;
    if (routeChanged) {
        workflows_.interrupt();
        teamText_.interrupt();
        if (page_) page_->invalidateWorkflowScheduleApproval();
    }
    if (imageRouteChanged || autoCompactContext != settings_.autoCompactContext) revokeHistoryAttachmentReferences();
    if (routeChanged || !autoCompactContext || settings_.imageInputEnabled != images) {
        for (const auto& run : admitting_)
            if (run->preparingBudget) run->stop.requestCancel();
    }
    if (routeChanged || !autoTitle) {
        ++titlePolicyGeneration_;
        for (auto& title : titleJobs_) title.stop.requestCancel();
    }
    QString error;
    if (clearKey) error = clearModelCredential(url);
    else if (!key.isEmpty()) error = saveModelCredential(url, key);
    if (!error.isEmpty()) { showError(error); return; }
    if (routeChanged) schedules_.invalidateTemplateRoute();
    if (imageRouteChanged) model_->invalidateContextMeasurements();
    QSettings prefs(prefsFile(directory_), QSettings::IniFormat);
    prefs.setValue("provider", provider);
    prefs.setValue("model", model.trimmed());
    prefs.setValue("endpoint", url.toString());
    prefs.setValue("imageInputModel", images ? model.trimmed() : QString{});
    prefs.setValue("imageInputEndpoint", images ? url.toString() : QString{});
    Settings saved{provider, model.trimmed(), url.toString(), hasModelCredential(url), images};
    const bool standardLocalChat = standardLocalChatRoute(saved);
    saved.autoCompactContext = autoCompactContext && standardLocalChat;
    prefs.setValue("autoCompactModel", saved.autoCompactContext ? saved.model : QString{});
    prefs.setValue("autoCompactEndpoint", saved.autoCompactContext ? saved.endpoint : QString{});
    saved.autoTitle = autoTitle && standardLocalChat;
    prefs.setValue("autoTitleModel", saved.autoTitle ? saved.model : QString{});
    prefs.setValue("autoTitleEndpoint", saved.autoTitle ? saved.endpoint : QString{});
    prefs.sync();
    if (prefs.status() != QSettings::NoError) {
        if (clearKey || !key.isEmpty()) invalidateHistoryAttachmentApproval();
        showError(tr("无法保存模型设置"));
        return;
    }
    if (routeChanged) {
        goalAgent_.revoke(selected_);
        revokeWorkspaceSearch();
    }
    const bool imageApprovalChanged = imageRouteChanged || settings_.autoCompactContext != saved.autoCompactContext;
    settings_ = saved;
    if (imageApprovalChanged) invalidateHistoryAttachmentApproval();
    lastError_.clear();
    render();
}

void SessionController::load(const QString& id)
{
    if (!open_ || stopping_) return;
    cancelDirectoryCandidates();
    const auto changedScope = [&](const Run& run) {
        return id != run.input.conversationId || filter_.workspace != run.originFilter.workspace ||
            filter_.archived != run.originFilter.archived;
    };
    for (const auto& run : admitting_) {
        if ((run->preparingBudget || !run->directories.isEmpty() || run->historyImage || run->readExcerpt) && changedScope(*run))
            run->stop.requestCancel();
    }
    for (const auto& run : runs_)
        if ((run->historyImage || run->readExcerpt) && !run->pending && changedScope(*run)) run->stop.requestCancel();
    historyReady_ = false;
    if (selected_ != id) {
        goalAgent_.revoke(selected_);
        goalAgent_.selectRecord({});
        planReviews_.selectRecord({});
        userQuestions_.selectRecords({});
        workflows_.selectRecords({});
        selected_ = id;
        summaries_.setHistory(id, {}, {});
        delegatedReviews_.clear();
        activeTeamBoard_.reset();
        openedTeamBoard_.reset();
        turns_.clear(); transcript_.clear(); lastError_.clear(); selectedPreset_.clear(); selectedTitle_.clear(); selectedWorkspaceId_.clear(); statistics_ = {};
    }
    render();
    const auto generation = ++refresh_;
    lane_.post([this, id, generation, filter = filter_, manualOrder = catalogOrder_.manual()](HistoryLane::Storage& db) {
        auto conversations = db->searchConversations(filter.title, filter.archived, filter.workspace);
        const auto catalog = manualOrder ? std::optional<QVector<HistoryConversation>>{db->catalogConversations()} : std::nullopt;
        auto workspaces = db->workspaces();
        auto active = db->conversation(id);
        const bool visible = active && active->archived == filter.archived &&
                             (!filter.workspace || active->workspaceId == *filter.workspace);
        auto turns = !visible ? QVector<HistoryTurn>{} : db->turns(id);
        auto goal = !visible ? std::optional<HistoryGoal>{} : db->goal(id);
        auto planReview = !visible ? std::optional<HistoryPlanReview>{} : db->planReview(id, filter.archived, active->workspaceId);
        auto questions = !visible ? QVector<HistoryUserQuestion>{} : db->userQuestions(id, filter.archived, active->workspaceId);
        auto workflows = !visible ? QVector<HistoryWorkflow>{} : db->workflows(id, filter.archived, active->workspaceId);
        auto delegatedReviews = !visible ? QVector<HistoryDelegatedReview>{} : db->delegatedReviews(id);
        auto teamResults = !visible ? QVector<HistoryTeamResultLink>{} : db->teamResultLinks(id, filter.archived, active->workspaceId);
        std::optional<HistoryTeamBoardRun> activeTeam;
        const auto runningTeam = std::find_if(turns.crbegin(), turns.crend(), [](const auto& turn) {
            return turn.presetId == teamTextPreset && (turn.status == "running" || turn.status == "cancelling");
        });
        if (runningTeam != turns.crend()) {
            activeTeam = db->teamBoardRun(id, runningTeam->runId, filter.archived, active->workspaceId);
            if (activeTeam && activeTeam->live) {
                for (const auto role : {ports::TeamTextRole::Reviewer, ports::TeamTextRole::Summarizer})
                    teamResults.append({runningTeam->runId, ports::teamTextChildId(activeTeam->identity, role), role});
            } else {
                activeTeam.reset();
            }
        }
        auto transcript = projectTranscript(turns, !visible ? QVector<HistoryEvent>{} : db->eventsAfter(id, 0),
                                            delegatedReviews, teamResults);
        auto stats = !visible ? ConversationStatistics{} : db->statistics(id);
        auto summary = !visible ? std::optional<HistorySummary>{} : db->activeSummary(id);
        return [this, generation, conversations, catalog, turns, delegatedReviews, activeTeam, transcript, stats, summary, goal, planReview, questions, workflows, id,
                workspaces, visible, active] {
            if (stopping_ || generation != refresh_) return;
            workspaces_ = workspaces;
            if (!id.isEmpty() && !visible) { jump_.reset(); load({}); return; }
            historyReady_ = true;
            conversations_ = conversations; turns_ = turns; transcript_ = transcript;
            if (catalog && catalogOrder_.manual()) {
                auto reconciled = catalogOrder_;
                if (reconciled.reconcile(*catalog)) saveCatalogOrder(std::move(reconciled));
            }
            delegatedReviews_ = delegatedReviews;
            activeTeamBoard_ = activeTeam;
            statistics_ = stats;
            const auto unpublished = [](const HistoryTurn& turn) {
                return (turn.presetId == reviewedPlanPreset && turn.status == "completed" && turn.text.isEmpty()) ||
                    (turn.presetId == userQuestionPreset && (turn.status != "completed" || turn.text.isEmpty())) ||
                    turn.presetId == workflowTemplatePreset || turn.presetId == teamTextPreset;
            };
            auto summaryTurns = turns;
            if (std::any_of(turns.cbegin(), turns.cend(), unpublished))
                summaryTurns.erase(std::remove_if(summaryTurns.begin(), summaryTurns.end(), unpublished), summaryTurns.end());
            summaries_.setHistory(id, summaryTurns, summary);
            selectedPreset_ = active ? active->preferredPreset : QString{};
            selectedTitle_ = active ? active->title : QString{};
            selectedWorkspaceId_ = active ? active->workspaceId : QString{};
            planReviews_.selectRecord(planReview);
            userQuestions_.selectRecords(questions);
            workflows_.selectRecords(workflows);
            if (const auto run = admitting_.value(id); run && run->preparingBudget &&
                run->compactionWorkspace != selectedWorkspaceId_)
                run->stop.requestCancel();
            goalAgent_.selectRecord(goal);
            render();
            if (page_) {
                const auto selected = page_->selectedTeamResult();
                if (selected && !selected->saved && (!activeTeam || selected->run != activeTeam->identity.owner.runId))
                    openTeamResult(id, selected->run, selected->childId);
            }
            if (jump_ && jump_->conversation == id && page_) {
                const auto hit = *jump_;
                jump_.reset();
                page_->revealHistoryHit(id, hit.run, hit.answer);
            }
        };
    }, [this, generation](const QString& reason) {
        if (stopping_ || generation != refresh_) return;
        if (page_) page_->closeConversationStatistics();
        showError(reason);
    });
}

void SessionController::render()
{
    reminders_.setModelRoute({usesEndpoint(settings_) ? ModelProvider::Vllm : ModelProvider::Replay,
                              settings_.model, QUrl(settings_.endpoint)});
    reminders_.select(selected_, open_ && historyReady_ && !stopping_);
    const bool goalBusy = goalAgent_.busyFor(selected_);
    const bool planReviewBusy = planReviews_.busyFor(selected_);
    const bool questionBusy = userQuestions_.busyFor(selected_);
    const bool workflowBusy = workflowBusyFor(selected_);
    summaries_.setRoute(settings_, open_ && historyReady_ && !stopping_ && !runs_.contains(selected_) &&
                        !admitting_.contains(selected_) && !goalBusy && !planReviewBusy && !questionBusy && !workflowBusy &&
                        !userQuestions_.waitingFor(selected_));
    if (!page_) return;
    QVector<ui::SessionSummary> sessions;
    const auto ordered = catalogOrder_.visibleOrder(conversations_, sessionCatalogMode_ == "flat");
    sessions.reserve(ordered.size());
    for (const auto& item : ordered)
        sessions.append({item.id, item.title, runs_.contains(item.id) || goalAgent_.busyFor(item.id) || planReviews_.busyFor(item.id) ||
                        userQuestions_.busyFor(item.id) || workflowBusyFor(item.id),
                         item.pinned, item.archived, item.workspaceId});
    QVector<ui::WorkspaceSummary> groups;
    HistoryWorkspace fileGroup;
    ui::WorkspaceReviewScope reviewScope;
    ports::WorkspaceSearchScope searchScope;
    const auto owner = selected_.isEmpty() ? filter_.workspace.value_or(QString{}) : selectedWorkspaceId_;
    for (const auto& group : workspaces_) {
        groups.append({group.id, group.name, group.rootPath});
        if (group.id == filter_.workspace.value_or(owner)) fileGroup = group;
        if (group.id == owner && !group.id.isEmpty() && files_.available() && !files_.changingRoot(owner) &&
            !group.rootPath.isEmpty() && !group.rootIdentity.isEmpty() && !stopping_)
            searchScope = {group.id, {group.rootPath, group.rootIdentity}, {}};
        if (group.id == owner && !group.rootIdentity.isEmpty() && !group.rootPath.isEmpty() && fileReview_.available() && !files_.changingRoot(owner) && !stopping_)
            reviewScope = {group.id, {group.rootPath, group.rootIdentity}};
    }
    files_.setWorkspace(fileGroup);
    page_->setFileScope(fileGroup.id, {fileGroup.rootPath, fileGroup.rootIdentity},
                        files_.available() && !files_.changingRoot(fileGroup.id) && !stopping_);
    page_->setWorkspaces(groups, filter_.workspace.value_or(QString{}), !filter_.workspace);
    page_->fileBrowser()->setSearchAvailable(fileSearch_.available() && !stopping_, fileSearch_.queryAvailable() && !stopping_);
    page_->fileBrowser()->setMediaAvailable(fileMedia_.available() && !stopping_);
    page_->setSessions(sessions, selected_, selectedTitle_);
    if (historyReady_) page_->setHistoryImageScope(selected_, owner, filter_.archived);
    schedules_.render();
    page_->setReviewScope(reviewScope);
    observedLiteralGeneration_ = fileSearch_.literalToolGeneration();
    page_->setWorkspaceSearchScope(searchScope, observedLiteralGeneration_);
    page_->setModelSettings(settings_);
    goalAgent_.render();
    page_->setHistoryRequired(!open_, !historyChoice_.isEmpty());
    page_->setHistoryLoading(opening_ || (open_ && !historyReady_));
    const bool statisticsReady = open_ && historyReady_ && !stopping_ && !selected_.isEmpty();
    page_->setConversationStatistics(statisticsReady ? selected_ : QString{}, statistics_);
    const bool baseAgentAvailable = agent_.has_value() && !agentLifetime_.isCancellationRequested();
    const bool planReviewAvailable = planReviews_.available();
    const bool questionAvailable = userQuestions_.available();
    const bool teamAvailable = teamText_.available() && !filter_.archived;
    page_->setAgentAvailable(baseAgentAvailable || planReviewAvailable || questionAvailable || teamAvailable);
    page_->setWorkspaceReadArtifactAvailable(!stopping_ && fileSearch_.readArtifactAvailable());
    QVector<ui::PresetChoice> choices;
    const bool canSearch = !searchScope.workspaceId.isEmpty() && fileSearch_.available() && usesEndpoint(settings_);
    observeSearchPresets_ = baseAgentAvailable && canSearch;
    observedSearchPresets_.clear();
    if (baseAgentAvailable) {
        const auto advertised = presets_->choices();
        if (observeSearchPresets_) observedSearchPresets_ = workspaceSearchPresetIds(advertised);
        for (const auto& preset : advertised) {
            const bool search = usesWorkspaceSearch(preset.id);
            if (search && !canSearch) continue;
            if (ports::isWorkspaceSearchSkillPreset(preset.id) && (filter_.archived || observedLiteralGeneration_.isEmpty() ||
                !isLocalModelEndpoint(QUrl(settings_.endpoint)) || settings_.model.trimmed().isEmpty())) continue;
            choices.append({preset.id, preset.label, !search && presets_->acceptsMaterials(preset.id)});
        }
    }
    if (planReviewAvailable) choices.append({QLatin1String(reviewedPlanPreset), tr("制定计划并审核"), false});
    if (questionAvailable) choices.append({QLatin1String(userQuestionPreset), tr("让 Agent 提问"), false});
    if (teamAvailable) choices.append({QLatin1String(teamTextPreset), tr("审阅并生成摘要"), false});
    page_->setPresets(choices, selected_.isEmpty() ? draftPreset_ : selectedPreset_);
    page_->setWorkflowTemplates(workflows_.templates());
    auto run = runs_.value(selected_);
    const auto admitting = admitting_.value(selected_);
    auto transcript = transcript_;
    workflows_.decorate(transcript);
    page_->setTranscript(transcript, run ? run->draft : QString{});
    page_->setRunState(goalBusy || planReviewBusy || questionBusy || workflowBusy || bool(run) || bool(admitting) || schedules_.busyFor(selected_),
        teamText_.cancelling(selected_) ||
        (admitting && admitting->preparingBudget && admitting->stop.token().isCancellationRequested()) ||
        (run && (run->stop.token().isCancellationRequested() ||
        (run->settling && run->review && run->review->stop.token().isCancellationRequested()))));
    auto approval = run ? run->approval : goalAgent_.approval();
    if (approval.canRetainReadArtifact && !fileSearch_.readArtifactAvailable()) approval.canRetainReadArtifact = false;
    page_->setApproval(approval);
    planReviews_.render();
    userQuestions_.render();
    QString status = lastError_;
    if (status.isEmpty() && admitting && admitting->preparingBudget)
        status = tr("正在检查上下文预算，必要时压缩较早的问答…");
    if (status.isEmpty() && statisticsReady && statistics_.usage.completedCalls) {
        const auto& u = statistics_.usage;
        status = tr("模型调用 %1 次，%2 次返回用量").arg(u.completedCalls).arg(u.reportedCalls);
        if (u.reportedCalls) status += tr(" · 输入 %1 / 输出 %2 Token").arg(u.inputTokens).arg(u.outputTokens);
    }
    page_->showStatus(status);
}

void SessionController::showError(const QString& message)
{
    lastError_ = message;
    if (page_) page_->showStatus(message);
}

void SessionController::submit(const QString& text, const QString& path, bool upload, bool agentMode,
                               const QString& submissionId, const QString& presetId, bool image, const QByteArray& sourceSha256)
{
    const QString before = selected_;
    auto reject = [&](const QString& why = {}) {
        if (page_) page_->rejectSend(before, submissionId);
        if (!why.isEmpty()) showError(why);
    };
    if (submissionId.isEmpty() || stopping_ || !open_ || !historyReady_ || text.trimmed().isEmpty() ||
        runs_.contains(before) || admitting_.contains(before) || goalAgent_.busyFor(before) || schedules_.busyFor(before) ||
        planReviews_.busyFor(before) || userQuestions_.busyFor(before) || userQuestions_.waitingFor(before) ||
        workflowBusyFor(before)) return reject();
    if (agentMode && presetId == teamTextPreset) {
        if (image || !path.isEmpty() || upload || (page_ && (!page_->submittedDirectories(before, submissionId).isEmpty() ||
            !page_->submittedReview(before, submissionId).workspace.isEmpty())))
            return reject(tr("审阅与摘要只接收本轮文字，所选资料仍留在草稿中。"));
        teamText_.start(text, submissionId);
        return;
    }
    const bool reviewedPlan = agentMode && presetId == reviewedPlanPreset;
    const bool question = agentMode && presetId == userQuestionPreset;
    if (reviewedPlan && (!planReviews_.available() || (!before.isEmpty() && filter_.archived)))
        return reject(tr("当前会话无法申请计划审核。"));
    if (question && (!userQuestions_.available() || (!before.isEmpty() && filter_.archived)))
        return reject(tr("当前会话无法开始 Agent 提问。"));
    if (agentMode && !reviewedPlan && !question && (!agent_ || agentLifetime_.isCancellationRequested())) {
        return reject(tr("Agent 当前不可用。请选择直接问答或重新启用插件。"));
    }
    if (agentMode && isSkillFamily(presetId) && (!ports::isSkillPreset(presetId) || !presets_->offers(presetId))) {
        render();
        return reject(tr("所选技能版本已下线，请重新选择"));
    }
    const auto excerpt = page_ ? page_->submittedExcerpt(before, submissionId) : ui::HistoryExcerpt{};
    const bool withExcerpt = !excerpt.runId.isEmpty();
    const auto file = page_ ? page_->submittedFile(before, submissionId) : ui::WorkspaceFileDraft{};
    const bool withFile = !file.digest.isEmpty();
    const auto readExcerpt = page_ ? page_->submittedWorkspaceReadArtifact(before, submissionId) : std::nullopt;
    const auto historyImage = image && path.isEmpty() && page_ ? page_->submittedHistoryImage(before, submissionId) : std::nullopt;
    if (image && ((!historyImage && (path.isEmpty() || sourceSha256.size() != 32)) || !upload || agentMode || !imageRoute(settings_)))
        return reject(tr("请为当前本机模型启用图片输入，并确认本轮图片的发送范围。"));
    if (historyImage && (historyImage->archived || historyImage->routeRevision != historyAttachmentRouteRevision_ ||
        !historyImageSourceCurrent(*historyImage) || !page_->historyImageApprovalCurrent(before, submissionId)))
        return reject(tr("历史图片引用或本轮发送许可已失效，草稿已保留。"));
    if (readExcerpt && (image || agentMode || !path.isEmpty() || !upload || !usesEndpoint(settings_) ||
        !isLocalModelEndpoint(QUrl(settings_.endpoint))))
        return reject(tr("请确认当前模型和本轮节录的发送许可。"));
    const bool withAttachment = !path.isEmpty() || historyImage.has_value() || readExcerpt.has_value();
    const bool withMaterial = withExcerpt || withFile || withAttachment;
    if ((withExcerpt && withFile) || (withAttachment && (withExcerpt || withFile))) return reject(tr("每次可选择一个文件或一段历史回答"));
    const bool workspaceSearch = agentMode && usesWorkspaceSearch(presetId);
    const bool searchSkill = agentMode && ports::isWorkspaceSearchSkillPreset(presetId);
    const bool acceptsMaterials = !agentMode || (!reviewedPlan && !question && !workspaceSearch && presets_->acceptsMaterials(presetId));
    if (!acceptsMaterials && withMaterial) return reject(tr("此预设只接收文字，所选资料仍留在草稿中"));
    if (usesEndpoint(settings_) && withMaterial && !upload) return reject(tr("请确认本轮材料的发送范围"));
    auto run = std::make_shared<Run>();
    run->attachesImage = image;
    run->imageSourceSha256 = sourceSha256;
    run->historyImage = historyImage;
    run->readExcerpt = readExcerpt;
    if (historyImage || readExcerpt) {
        run->historyAttachmentPage = page_;
        run->originFilter = filter_;
    }
    if (readExcerpt) run->readArtifactLifetime = fileSearch_.readArtifactLifetime();
    run->input = {before, submissionId, text, settings_.provider, settings_.model,
        usesEndpoint(settings_) ? settings_.endpoint : QStringLiteral("local:replay"), {}, agentMode ? "agent" : "direct"};
    if (before.isEmpty()) run->input.workspaceId = filter_.workspace.value_or(QString{});
    run->input.allowAutomaticTitle = before.isEmpty() && !agentMode && settings_.autoTitle;
    run->titlePolicyGeneration = titlePolicyGeneration_;
    run->file = file;
    if (page_ && !searchSkill) {
        const auto directories = page_->submittedDirectories(before, submissionId);
        if ((reviewedPlan || question) && !directories.isEmpty()) return reject(tr("此预设只接收文字，目录引用仍留在草稿中。"));
        const auto owner = before.isEmpty() ? run->input.workspaceId : selectedWorkspaceId_;
        QSet<QString> paths;
        for (const auto& dir : directories) {
            if (dir.workspace != owner || !files_.matchesWorkspace(owner, dir.root) || !ui::isWorkspaceDirectoryPath(dir.relative))
                return reject(tr("目录引用已失效。请重新选择目录，或移除引用后发送。"));
            if (paths.contains(dir.relative)) continue;
            paths.insert(dir.relative);
            run->directories.append(dir);
        }
        if (!run->directories.isEmpty()) {
            run->directoryPage = page_;
            run->directoryScope = files_.directoryScopeLifetime();
        }
    }
    const auto review = page_ ? page_->submittedReview(before, submissionId) : ui::WorkspaceReviewScope{};
    if (!reviewedPlan && !question && !searchSkill && !review.workspace.isEmpty()) {
        run->review = fileReview_.request(review);
        run->input.reviewFiles = true;
    }
    run->settings = settings_;
    if (!historyAttachmentAdmissionCurrent(*run))
        return reject(tr("来源或本轮发送许可已失效，草稿已保留。"));
    run->acceptsMaterials = acceptsMaterials;
    run->presetId = agentMode ? presetId : QString{};
    run->input.presetId = run->presetId;
    if (reviewedPlan) {
        run->planReviewWorkspace = before.isEmpty() ? run->input.workspaceId : selectedWorkspaceId_;
        run->planReviewGeneration = planReviews_.generation();
        run->planReviewLifetime = planReviews_.lifetime();
    }
    if (question) {
        run->questionWorkspace = before.isEmpty() ? run->input.workspaceId : selectedWorkspaceId_;
        run->questionGeneration = userQuestions_.generation();
        run->questionLifetime = userQuestions_.lifetime();
    }
    if (workspaceSearch) {
        run->searchScope = page_ ? page_->submittedSearch(before, submissionId) : ports::WorkspaceSearchScope{};
        run->searchFilesBinding = files_.lifetime();
        run->searchBinding = fileSearch_.lifetime();
        run->searchAgentBinding = agentLifetime_;
        if (searchSkill) {
            run->searchToolGeneration = page_ ? page_->submittedSearchSkillGeneration(before, submissionId) : QString{};
            run->searchToolBinding = fileSearch_.toolLifetime();
            run->input.workspaceSearchSkill = HistoryWorkspaceSearchSkillSelection{run->searchScope, run->searchToolGeneration};
        }
        const auto owner = before.isEmpty() ? run->input.workspaceId : selectedWorkspaceId_;
        if (run->searchScope.workspaceId != owner || !workspaceSearchCurrent(*run))
            return reject(tr("请先选择已关联、可检索的工作区目录及本机模型"));
        const auto& scope = run->searchScope;
        auto confirmation = tr("目录：%1\n子目录：%2\n模型：%3\n端点：%4\n先发送本轮消息。模型提出查询后，须批准才能检索并向同一模型发送匹配结果。")
            .arg(scope.root.path, scope.relativeDirectory.isEmpty() ? tr("整个目录") : scope.relativeDirectory,
                 run->settings.model, run->settings.endpoint);
        if (searchSkill) confirmation.prepend(tr("技能版本：%1\n").arg(run->presetId));
        ui::askSendScope(page_, this, ui::SendScope::WorkspaceSearch, confirmation,
            [this, page = page_, run, before, submissionId, epoch = refresh_](std::optional<bool> consent) {
                if (consent != true || !page || page != page_ || selected_ != before || epoch != refresh_ ||
                    !historyReady_ || runs_.contains(before) || admitting_.contains(before) ||
                    goalAgent_.busyFor(before) || !workspaceSearchCurrent(*run)) {
                    if (page) page->rejectSend(before, submissionId);
                    return;
                }
                admit(run, {}, false);
            });
        return;
    }
    if (run->presetId == "skill-routing") {
        run->routing = presets_->routing(page_ ? page_->submittedSkills(before, submissionId) : QVector<ports::AgentPreset>{});
        if (run->routing.choices.isEmpty()) return reject(tr("可用技能目录已更改。请查看当前目录后重新发送。"));
    }
    if (withExcerpt) {
        const auto source = std::find_if(turns_.cbegin(), turns_.cend(), [&](const HistoryTurn& turn) {
            return turn.runId == excerpt.runId && turn.status == "completed";
        });
        const auto content = source == turns_.cend() ? QString{} : excerpt.textFrom(source->text);
        if (content.isEmpty()) return reject(tr("这段历史引用已失效，请重新选择"));
        const auto bytes = content.toUtf8();
        if (bytes.size() > 4 * 1024 * 1024) return reject(tr("请选择不超过 4 MiB 的历史片段"));
        run->input.materials.append({excerpt.materialName(), bytes, true, run->input.endpoint, {}, {}});
    } else if (!readExcerpt && !usesOnlyCurrentText(run->presetId)) {
        run->previous = summaries_.messagesForRun();
    }
    if (!readExcerpt && !usesOnlyCurrentText(run->presetId) && !withExcerpt && usesEndpoint(run->settings) && std::any_of(turns_.begin(), turns_.end(), [&](const HistoryTurn& turn) {
        return turn.status == "completed" && (turn.presetId != reviewedPlanPreset || !turn.text.isEmpty()) &&
            (!turn.materials.isEmpty() || turn.image || turn.endpoint != settings_.endpoint ||
             (ports::isWorkspaceSearchSkillPreset(turn.presetId) && turn.model != run->settings.model));
    })) {
        const auto historyText = summaries_.usesStoredSummary() ? tr("已应用的会话摘要及后续问答") : tr("本会话以前已完成的问答文字");
        auto description = tr("本轮是否将%1发送到 %2（%3）？").arg(historyText, run->settings.model, run->settings.endpoint);
        if (run->historyImage) description += tr("\n本轮选中的历史图片仍按单独批准的范围发送。");
        if (run->settings.autoCompactContext && run->input.mode == "direct" && !run->input.reviewFiles) {
            description += tr("\n符合条件时，本机服务会计量本轮输入和获准的历史文字，并按需摘要旧问答。未选中的旧图片和资料留在原历史。");
        }
        ui::askSendScope(page_, this, ui::SendScope::ConversationHistory, description,
            [this, page = page_, run, path, upload, before, submissionId, epoch = refresh_](std::optional<bool> consent) {
                if (!consent || stopping_ || !page || page != page_ || selected_ != before || epoch != refresh_ ||
                    !historyReady_ || runs_.contains(before) || admitting_.contains(before) ||
                    settings_.model != run->settings.model || settings_.provider != run->settings.provider ||
                    settings_.endpoint != run->settings.endpoint || (run->attachesImage && !imageRoute(settings_)) ||
                    !historyAttachmentAdmissionCurrent(*run)) {
                    if (page) page->rejectSend(before, submissionId);
                    return;
                }
                run->includeHistoryConfirmed = *consent;
                if (!*consent) run->previous.clear();
                admit(run, path, upload);
            });
        return;
    }
    admit(run, path, upload);
}

void SessionController::retry(const QString& taskId)
{
    if (!open_ || !historyReady_ || stopping_ || runs_.contains(selected_) || admitting_.contains(selected_) ||
        goalAgent_.busyFor(selected_) || planReviews_.busyFor(selected_) || userQuestions_.busyFor(selected_) ||
        userQuestions_.waitingFor(selected_) || workflowBusyFor(selected_) || schedules_.busyFor(selected_)) return;
    auto existing = std::find_if(turns_.crbegin(), turns_.crend(), [&](const auto& t) { return t.taskId == taskId; });
    if (existing == turns_.crend() || existing->status == "completed" || existing->mode == "goal") return;
    const auto original = *existing;
    if (usesWorkspaceSearch(original.presetId) || original.presetId == workflowTemplatePreset ||
        original.presetId == teamTextPreset) return;
    const bool reviewedPlan = original.presetId == reviewedPlanPreset;
    const bool question = original.presetId == userQuestionPreset;
    if (reviewedPlan && (!planReviews_.available() || filter_.archived)) {
        showError(tr("当前会话无法申请计划审核。")); return;
    }
    if (question && (!userQuestions_.available() || filter_.archived || original.provider != settings_.provider ||
        original.model != settings_.model || (usesEndpoint(settings_) && original.endpoint != settings_.endpoint))) {
        showError(tr("请启用询问服务并切回原模型后重试。")); return;
    }
    if (original.mode == "agent" && !reviewedPlan && !question && (!agent_ || agentLifetime_.isCancellationRequested())) {
        showError(tr("重试此任务需要 Agent 和 Harness")); return;
    }
    if (isSkillFamily(original.presetId) && (!ports::isSkillPreset(original.presetId) || !presets_->offers(original.presetId))) {
        showError(tr("原技能版本已下线，无法重试")); return;
    }
    if (original.provider != "replay" && original.provider != "vllm") { showError(tr("原模型尚未接入")); return; }
    const auto origin = selected_;
    auto run = std::make_shared<Run>();
    run->settings = {original.provider, original.model, original.endpoint, false};
    run->input = {origin, QUuid::createUuid().toString(QUuid::WithoutBraces), original.prompt, original.provider,
        original.model, original.endpoint, original.materials, original.mode};
    if (original.image) {
        if (!imageRouteMatches(settings_, run->input)) {
            showError(tr("请选回本轮获准的本机模型，并启用图片输入后重试。"));
            return;
        }
        run->settings = settings_;
        run->attachesImage = true;
        run->input.image = original.image;
    }
    run->presetId = original.presetId;
    run->acceptsMaterials = original.mode != "agent" || (!reviewedPlan && !question && presets_->acceptsMaterials(original.presetId));
    run->input.presetId = original.presetId;
    if (reviewedPlan) {
        run->planReviewWorkspace = selectedWorkspaceId_;
        run->planReviewGeneration = planReviews_.generation();
        run->planReviewLifetime = planReviews_.lifetime();
    }
    if (question) {
        run->questionWorkspace = selectedWorkspaceId_;
        run->questionGeneration = userQuestions_.generation();
        run->questionLifetime = userQuestions_.lifetime();
    }
    if (original.presetId == "skill-routing") {
        run->routing = presets_->routing(presets_->choices());
        if (run->routing.choices.isEmpty()) { showError(tr("当前没有可用于重试的技能目录")); return; }
    }
    if (usesEndpoint(run->settings) || original.presetId == "skill-routing") {
        QStringList files;
        for (const auto& m : original.materials) files << m.name;
        auto scopeText = question || usesOnlyCurrentText(original.presetId)
            ? tr("将原问题的本轮文字重新发送至 %1？").arg(original.endpoint)
            : tr("重发原问题及已选快照到 %1？\n%2").arg(original.endpoint, files.join(", "));
        if (original.image) scopeText = tr("将原问题和保存的图片重新发送给 %1？\n%2\n图片：%3")
            .arg(original.model, original.endpoint, original.image->name);
        if (original.presetId == "skill-routing") {
            QStringList entries;
            for (const auto& skill : run->routing.choices) entries.append(skill.name + " · " + skill.label);
            scopeText += tr("\n本轮同时提供以下技能目录供模型选择：\n") + entries.join('\n');
        }
        ui::askSendScope(page_, this, ui::SendScope::Retry, scopeText,
            [this, run, taskId, origin, page = page_, epoch = refresh_](std::optional<bool> consent) {
                if (consent.value_or(false) && !stopping_ && page && page == page_ && origin == selected_ &&
                    epoch == refresh_ && historyReady_ && !runs_.contains(origin) && !admitting_.contains(origin) &&
                    (!run->attachesImage || imageRouteMatches(settings_, run->input)))
                    admit(run, {}, false, taskId);
            });
        return;
    }
    admit(run, {}, false, taskId);
}

void SessionController::admit(std::shared_ptr<Run> run, const QString& path, bool upload, const QString& retryTask)
{
    const QString before = run->input.conversationId;
    if (run->presetId == reviewedPlanPreset && !planReviews_.current(run->planReviewGeneration))
        return rejectAdmission(before, run->input.requestKey, tr("计划审核插件已变更，草稿已保留。"));
    if (run->presetId == userQuestionPreset && !userQuestions_.current(run->questionGeneration))
        return rejectAdmission(before, run->input.requestKey, tr("询问插件已变更，草稿已保留。"));
    if (goalAgent_.busyFor(before) || schedules_.busyFor(before) || planReviews_.busyFor(before) ||
        userQuestions_.busyFor(before) || userQuestions_.waitingFor(before) || workflowBusyFor(before) ||
        !historyAttachmentAdmissionCurrent(*run)) {
        if (page_ && retryTask.isEmpty()) page_->rejectSend(before, run->input.requestKey);
        return;
    }
    summaries_.closeDialog();
    admitting_.insert(before, run);
    lastError_.clear();
    run->originFilter = filter_;
    if (!run->directories.isEmpty()) {
        render();
        return verifyDirectoryReferences(run, path, upload);
    }
    prepareAdmission(run, path, upload, retryTask);
}

bool SessionController::directoryReferencesCurrent(const Run& run) const
{
    if (run.directories.isEmpty()) return true;
    const auto& reference = run.directories.first();
    const auto owner = selected_.isEmpty() ? run.input.workspaceId : selectedWorkspaceId_;
    return !stopping_ && open_ && run.directoryPage && run.directoryPage == page_ &&
        selected_ == run.input.conversationId && filter_.workspace == run.originFilter.workspace &&
        filter_.archived == run.originFilter.archived && !run.directoryScope.isCancellationRequested() &&
        !run.stop.token().isCancellationRequested() && reference.workspace == owner &&
        files_.matchesWorkspace(owner, reference.root);
}

void SessionController::revokeDirectoryReferences(const QString& conversation, const QString& workspace)
{
    for (const auto& run : admitting_) {
        if (run->directories.isEmpty() || (!conversation.isEmpty() && conversation != run->input.conversationId) ||
            (!workspace.isEmpty() && workspace != run->directories.first().workspace)) continue;
        run->stop.requestCancel();
    }
}

void SessionController::verifyDirectoryReferences(std::shared_ptr<Run> run, const QString& path, bool upload, int index)
{
    const auto reject = [this, run] {
        rejectAdmission(run->input.conversationId, run->input.requestKey,
                        tr("目录引用已失效。草稿已保留，请重新选择目录，或移除引用后发送。"));
    };
    if (!directoryReferencesCurrent(*run)) return reject();
    if (index == run->directories.size()) return prepareAdmission(run, path, upload, {});
    const auto& reference = run->directories.at(index);
    files_.listDirectory(reference.workspace, reference.root, reference.relative, run->stop,
        [this, run, path, upload, index, reject](QString error, ports::WorkspaceListing) {
            if (!error.isEmpty()) return reject();
            verifyDirectoryReferences(run, path, upload, index + 1);
        });
}

void SessionController::prepareAdmission(std::shared_ptr<Run> run, const QString& path, bool upload, const QString& retryTask)
{
    if (run->readExcerpt && !run->readExcerptSource) return resolveWorkspaceReadExcerpt(run, path, upload);
    const auto before = run->input.conversationId;
    const bool attached = !path.isEmpty() || !run->file.digest.isEmpty() || !run->input.materials.isEmpty() || run->historyImage;
    std::optional<QVector<ContextSummaryTurn>> budgetTurns;
    if (run->settings.autoCompactContext && settings_.autoCompactContext && retryTask.isEmpty() &&
        before == selected_ && run->input.mode == "direct" && !run->input.reviewFiles && (!attached || upload)) {
        if (!run->previous.isEmpty())
            budgetTurns = contextTextTurns(turns_, run->input, run->includeHistoryConfirmed, attached);
        else if (attached)
            budgetTurns.emplace();
    }
    if (budgetTurns) {
        run->preparingBudget = true;
        run->compactionPage = page_;
        run->compactionWorkspace = selectedWorkspaceId_;
    }

    auto prepare = [this, run, path, upload, retryTask, turns = std::move(budgetTurns)]() mutable {
        if (!turns) return commitAdmission(run, path, upload, retryTask);
        if (!compactionCurrent(*run))
            return rejectAdmission(run->input.conversationId, run->input.requestKey, tr("发送范围已变化，草稿已保留。"));
        if (path.isEmpty() && run->file.digest.isEmpty() && !run->historyImage) return startCompaction(run, std::move(*turns));

        lane_.post([this, run, path, upload, turns = std::move(*turns)](HistoryLane::Storage& db) mutable {
            if (run->stop.token().isCancellationRequested()) throw std::runtime_error("本轮发送已取消");
            captureAdmissionInput(*db, *run, path, upload);
            run->inputCaptured = true;
            return [this, run, turns = std::move(turns)]() mutable { startCompaction(run, std::move(turns)); };
        }, [this, before = run->input.conversationId, token = run->input.requestKey](const QString& error) {
            rejectAdmission(before, token, error);
        });
    };
    render();
    if (run->file.digest.isEmpty()) return prepare();
    files_.snapshot(run->file, run->stop, [this, run, before, prepare = std::move(prepare)](QString error, ports::WorkspaceText text) mutable {
        if (stopping_ || run->stop.token().isCancellationRequested()) error = tr("本轮发送已取消");
        if (!error.isEmpty()) return rejectAdmission(before, run->input.requestKey, error);
        run->workspaceBytes = std::move(text.utf8);
        prepare();
    });
}

void SessionController::resolveWorkspaceReadExcerpt(std::shared_ptr<Run> run, const QString& path, bool upload)
{
    const auto reject = [this, run] {
        rejectAdmission(run->input.conversationId, run->input.requestKey,
                        tr("文件读取产物或节录许可已失效，草稿已保留。"));
    };
    if (!upload || !historyAttachmentAdmissionCurrent(*run)) return reject();
    const auto source = run->readExcerpt->source;
    lane_.post([this, run, path, upload, source, reject](HistoryLane::Storage& db) {
        const auto reference = db ? db->workspaceReadArtifact(source.conversation, source.run, source.archived, source.workspace) :
                                    std::nullopt;
        return [this, run, path, upload, source, reject, reference] {
            if (!reference || reference->relativeFile != source.name || reference->key.fileSha256 != source.fileSha256 ||
                !historyAttachmentAdmissionCurrent(*run)) return reject();
            const auto bytes = fileSearch_.openReadArtifact(*model_, reference->key);
            if (!bytes || !historyAttachmentAdmissionCurrent(*run)) return reject();
            const auto text = run->readExcerpt->textFrom(*bytes).toUtf8();
            if (text.isEmpty() || text.size() > ports::maxWorkspaceToolResultBytes) return reject();
            run->readExcerptSource = reference;
            run->input.materials.append({tr("工作区读取结果片段"), text, true, run->input.endpoint, {}, {}});
            prepareAdmission(run, path, upload, {});
        };
    }, [reject](const QString&) { reject(); });
    render();
}

void SessionController::captureAdmissionInput(HistoryStore& db, Run& run, const QString& path, bool upload)
{
    if (run.historyImage) {
        const auto& reference = *run.historyImage;
        if ((!upload && !run.inputCaptured) || run.stop.token().isCancellationRequested())
            throw std::runtime_error("历史图片的本轮发送许可已失效。");
        auto saved = db.imageForPreview(reference.conversation, reference.run, reference.archived, reference.workspace);
        if (!saved || saved->name != reference.name || saved->mimeType != reference.mimeType || saved->sha256 != reference.sha256 ||
            run.stop.token().isCancellationRequested())
            throw std::runtime_error("历史图片引用或本轮发送许可已失效，草稿已保留。");
        // Once measured, keep the exact bytes captured for the meter. The
        // second scoped lookup before admission verifies the source still exists.
        if (!run.inputCaptured) run.input.image = std::move(saved);
        return;
    }
    const bool allowed = !usesEndpoint(run.settings) || upload;
    if (!run.file.digest.isEmpty()) {
        const auto& file = run.file;
        const auto conversation = run.input.conversationId.isEmpty() ? std::optional<HistoryConversation>{}
                                                                     : db.conversation(run.input.conversationId);
        const auto workspace = conversation ? conversation->workspaceId : run.input.workspaceId;
        if (workspace != file.workspace || !db.workspaceRootMatches(file.workspace, file.root.path, file.root.identity))
            throw std::runtime_error("Workspace or selected directory has changed. Select the file again.");
        if (!run.inputCaptured)
            run.input.materials.append(snapshotBytes(file.relative, std::move(run.workspaceBytes), allowed, run.input.endpoint));
    }
    if (!path.isEmpty()) {
        if (run.attachesImage) run.input.image = snapshotImage(path, run.imageSourceSha256);
        else run.input.materials.append(snapshot(path, allowed, run.input.endpoint));
    }
}

bool SessionController::compactionCurrent(const Run& run) const
{
    return run.preparingBudget && run.compactionPage && directoryReferencesCurrent(run) && historyAttachmentAdmissionCurrent(run) &&
        run.compactionPage == page_ && !stopping_ && !run.stop.token().isCancellationRequested() &&
        selected_ == run.input.conversationId && admitting_.value(selected_).get() == &run &&
        filter_.workspace == run.originFilter.workspace && filter_.archived == run.originFilter.archived &&
        selectedWorkspaceId_ == run.compactionWorkspace &&
        (run.file.digest.isEmpty() || !files_.changingRoot(run.file.workspace)) &&
        settings_.autoCompactContext && settings_.provider == run.settings.provider &&
        settings_.model == run.settings.model && settings_.endpoint == run.settings.endpoint &&
        (!run.attachesImage || imageRouteMatches(settings_, run.input));
}

void SessionController::startCompaction(const std::shared_ptr<Run>& run, QVector<ContextSummaryTurn> turns)
{
    const auto before = run->input.conversationId;
    if (!compactionCurrent(*run) || !contextTextTurns({}, run->input, false, true))
        return rejectAdmission(before, run->input.requestKey, tr("发送范围已变化，草稿已保留。"));
    try {
        run->compaction.emplace(std::async(std::launch::async,
            [input = run->input, turns = std::move(turns), expected = summaries_.storedSummary(),
             approvedPrevious = run->previous, allowAttachedHistoryText = run->includeHistoryConfirmed,
             imageInputEnabled = run->settings.imageInputEnabled, token = run->stop.token(), directories = run->directoryScope,
             artifact = run->readArtifactLifetime] {
                return compactContext(input, turns, expected, approvedPrevious, allowAttachedHistoryText,
                    imageInputEnabled, [&] {
                        return token.isCancellationRequested() || directories.isCancellationRequested() || artifact.isCancellationRequested();
                    });
            }));
    } catch (const std::exception& error) {
        rejectAdmission(before, run->input.requestKey, QString::fromUtf8(error.what()));
    }
}

void SessionController::pollCompaction(const std::shared_ptr<Run>& run)
{
    if (!run->compaction || !run->compaction->valid() ||
        run->compaction->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    ContextCompactionResult result;
    try {
        result = run->compaction->get();
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
    } catch (...) {
        result.error = tr("无法完成自动压缩");
    }
    if (!compactionCurrent(*run)) result.error = tr("本轮发送已取消");
    if (!result.error.isEmpty())
        return rejectAdmission(run->input.conversationId, run->input.requestKey, result.error);
    if (result.summary) {
        run->previous = std::move(result.previous);
        run->summaryUpdate = std::move(result.summary);
        run->summaryUsage = result.usage;
    }
    commitAdmission(run, {}, false, {});
}

void SessionController::commitAdmission(std::shared_ptr<Run> run, const QString& path, bool upload, const QString& retryTask)
{
    const auto before = run->input.conversationId;
    if (!directoryReferencesCurrent(*run))
        return rejectAdmission(before, run->input.requestKey, tr("目录引用已失效，草稿已保留。"));
    if (!historyAttachmentAdmissionCurrent(*run))
        return rejectAdmission(before, run->input.requestKey, tr("来源或本轮发送许可已失效，草稿已保留。"));
    lane_.post([this, run, before, path, upload, retryTask, scope = run->originFilter.workspace, archived = run->originFilter.archived](HistoryLane::Storage& db) {
        const bool reviewedPlan = run->presetId == reviewedPlanPreset;
        const bool question = run->presetId == userQuestionPreset;
        if (reviewedPlan) {
            const auto owner = before.isEmpty() ? std::optional<HistoryConversation>{} : db->conversation(before);
            if (run->stop.token().isCancellationRequested() || run->planReviewLifetime.isCancellationRequested() ||
                (!before.isEmpty() && (!owner || owner->archived || owner->workspaceId != run->planReviewWorkspace)))
                throw std::runtime_error("计划审核的会话范围已变更，草稿已保留。");
        }
        if (question) {
            const auto owner = before.isEmpty() ? std::optional<HistoryConversation>{} : db->conversation(before);
            if (run->stop.token().isCancellationRequested() || run->questionLifetime.isCancellationRequested() ||
                (!before.isEmpty() && (!owner || owner->archived || owner->workspaceId != run->questionWorkspace)))
                throw std::runtime_error("询问的会话范围已变更，草稿已保留。");
        }
        if (!run->directories.isEmpty()) {
            const auto& directory = run->directories.first();
            const auto conversation = before.isEmpty() ? std::optional<HistoryConversation>{} : db->conversation(before);
            const bool ownerMatches = before.isEmpty() ? directory.workspace == run->input.workspaceId :
                conversation && conversation->workspaceId == directory.workspace && conversation->archived == archived;
            if (!ownerMatches || run->stop.token().isCancellationRequested() || run->directoryScope.isCancellationRequested() ||
                !db->workspaceRootMatches(directory.workspace, directory.root.path, directory.root.identity))
                throw std::runtime_error("The directory reference scope changed. The draft was kept.");
        }
        if (run->preparingBudget && !before.isEmpty()) {
            const auto owner = db->conversation(before);
            if (!owner || owner->archived != archived || owner->workspaceId != run->compactionWorkspace)
                throw std::runtime_error("The approved conversation scope has changed. Please try again.");
        }
        if (run->readExcerpt) {
            const auto& source = run->readExcerpt->source;
            const auto current = db->workspaceReadArtifact(before, source.run, source.archived, source.workspace);
            if (!current || !run->readExcerptSource || !sameWorkspaceReadArtifact(current->key, run->readExcerptSource->key) ||
                run->stop.token().isCancellationRequested() || run->readArtifactLifetime.isCancellationRequested())
                throw std::runtime_error("文件读取产物或节录许可已失效，草稿已保留。");
        }
        if (!run->searchScope.workspaceId.isEmpty()) {
            const auto owner = before.isEmpty() ? run->input.workspaceId : db->conversation(before).value_or(HistoryConversation{}).workspaceId;
            const auto& search = run->searchScope;
            if (owner != search.workspaceId || !db->workspaceRootMatches(owner, search.root.path, search.root.identity))
                throw std::runtime_error("The workspace search scope has changed. Select the directory again.");
        }
        if (run->review) {
            const auto& scope = run->review->scope;
            const auto owner = before.isEmpty() ? run->input.workspaceId :
                db->conversation(before).value_or(HistoryConversation{}).workspaceId;
            if (owner != scope.workspace || !db->workspaceRootMatches(scope.workspace, scope.root.path, scope.root.identity))
                run->review->stop.requestCancel();
        }
        captureAdmissionInput(*db, *run, path, upload);
        if (run->attachesImage && !retryTask.isEmpty()) {
            auto saved = db->imageForRetry(before, retryTask, run->input.model, run->input.endpoint);
            if (!saved || !run->input.image || saved->sha256 != run->input.image->sha256)
                throw std::runtime_error("Cannot verify the image from the original attempt.");
            run->input.image = std::move(saved);
        }
        const auto approvedImage = run->input.image ? run->input.image->sha256 : QByteArray{};
        const bool searchSkill = run->input.workspaceSearchSkill.has_value();
        const std::function<bool()> cancelled = reviewedPlan || question || run->preparingBudget || !run->directories.isEmpty() ||
            run->historyImage || run->readExcerpt || searchSkill
            ? std::function<bool()>{[token = run->stop.token(), directories = run->directoryScope,
                                    artifact = run->readArtifactLifetime, planReview = run->planReviewLifetime,
                                    questionBinding = run->questionLifetime, searchSkill, tool = run->searchToolBinding,
                                    search = run->searchBinding, files = run->searchFilesBinding, agent = run->searchAgentBinding] {
                return token.isCancellationRequested() || directories.isCancellationRequested() ||
                    artifact.isCancellationRequested() || planReview.isCancellationRequested() || questionBinding.isCancellationRequested() ||
                    (searchSkill && (tool.isCancellationRequested() || search.isCancellationRequested() || files.isCancellationRequested() ||
                                     agent.isCancellationRequested()));
            }}
            : std::function<bool()>{};
        run->admission = retryTask.isEmpty() ? db->submit(run->input, run->summaryUpdate, cancelled)
                                            : db->retry(retryTask, run->input.requestKey, approvedImage);
        if (reviewedPlan)
            run->planReviewScope = ports::PlanReviewScope{db->reminderScope(), run->admission.conversationId,
                                                         run->planReviewWorkspace, run->admission.runId};
        if (question && !run->admission.replayed) {
            const ports::UserQuestionScope owner{db->reminderScope(), run->admission.conversationId,
                                                 run->questionWorkspace, run->admission.runId};
            auto baseline = UserQuestionConnection::freeze(run->previous, run->input.prompt);
            if (!db->openUserQuestion(run->admission, owner, baseline)) {
                db->finish(run->admission.runId, run->admission.attemptId, HistoryOutcome::Failed, tr("无法保存获准的询问请求。"));
                throw std::runtime_error("无法保存获准的询问请求，草稿已保留。");
            }
            run->questionRecord = HistoryUserQuestion{owner, run->admission, run->input.provider, run->input.model,
                                                      run->input.endpoint, std::move(baseline), {}, HistoryUserQuestionState::Running};
        }
        auto history = db->turns(run->admission.conversationId, HistoryTurnScope::OrdinaryContext);
        if (run->presetId == "material-workflow") {
            run->workflow.taskId = run->admission.taskId;
            for (const auto& turn : history)
                if (turn.taskId == run->workflow.taskId) run->workflow.runs.insert(turn.runId);
            if (!retryTask.isEmpty()) {
                const QString prefix = QStringLiteral("llm.decision/");
                for (const auto& event : db->eventsAfter(run->admission.conversationId, 0)) {
                    if (event.taskId != retryTask || event.updateId != prefix + "workflow-read") continue;
                    if (event.kind == "decision_allowed") run->workflow.priorApprovals[event.runId].insert("workflow-read");
                    if (event.kind == "decision_allowed" || event.kind == "decision_denied")
                        run->workflow.decidedRuns.insert(event.runId);
                }
            }
        }
        return [this, run, before, history, scope, archived] {
            const bool staleDirectories = !directoryReferencesCurrent(*run);
            const bool staleAttachment = !historyAttachmentAdmissionCurrent(*run);
            const bool staleSearchSkill = run->input.workspaceSearchSkill && !workspaceSearchCurrent(*run);
            const bool stale = staleDirectories || staleAttachment || staleSearchSkill;
            const bool follow = !stale && selected_ == before && filter_.workspace == scope && filter_.archived == archived;
            if (run->preparingBudget && !compactionCurrent(*run)) run->stop.requestCancel();
            admitting_.remove(before);
            if (stopping_) run->stop.requestCancel();
            if (stale) {
                run->stop.requestCancel();
                if (page_) page_->rejectSend(before, run->input.requestKey);
                showError(staleSearchSkill ? tr("检索技能或目录许可已失效，草稿已保留。") :
                    staleAttachment ? tr("来源或本轮发送许可已失效，草稿已保留。") : tr("目录引用已失效，草稿已保留。"));
            } else if (page_) page_->acceptSend(before, run->input.requestKey, run->admission.conversationId);
            if (follow && before.isEmpty() && archived) {
                ++catalogOrderScope_;
                filter_.archived = false;
                if (page_) page_->setCatalogFilter(filter_.title, false);
            }
            if (run->admission.replayed) {
                if (follow) load(run->admission.conversationId);
                return;
            }
            publishRunDiagnostic(run->admission);
            if (run->questionRecord) {
                if (follow) load(run->admission.conversationId);
                else load(selected_);
                userQuestions_.start(std::move(*run->questionRecord), run->questionGeneration, run->stop.token());
                return;
            }
            if (!stale && run->input.allowAutomaticTitle && run->titlePolicyGeneration == titlePolicyGeneration_ && !stopping_)
                titleJobs_.insert(run->admission.conversationId, TitleJob{run->input.workspaceId, {}});
            runs_.insert(run->admission.conversationId, run);
            if (follow) load(run->admission.conversationId);
            else load(selected_);
            if (run->review && !run->stop.token().isCancellationRequested())
                fileReview_.begin(run->review, [this, run, history] { dispatch(run, history); });
            else dispatch(run, history);
        };
    }, [this, before, run](const QString& error) {
        const auto reason = !historyAttachmentAdmissionCurrent(*run) ? tr("来源或本轮发送许可已失效，草稿已保留。") :
            !directoryReferencesCurrent(*run) ? tr("目录引用已失效，草稿已保留。") : error;
        rejectAdmission(before, run->input.requestKey, reason);
    });
}

void SessionController::rejectAdmission(const QString& before, const QString& token, const QString& error)
{
    admitting_.remove(before);
    if (page_) page_->rejectSend(before, token);
    showError(error);
    render();
}

void SessionController::dispatch(std::shared_ptr<Run> run, QVector<HistoryTurn> history)
{
    if (!run->directories.isEmpty() && (run->stop.token().isCancellationRequested() || run->directoryScope.isCancellationRequested())) {
        run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Directory reference scope changed before dispatch"));
        return;
    }
    if (!historyAttachmentAdmissionCurrent(*run, false)) {
        run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "History attachment authorization changed before dispatch"));
        return;
    }
    ModelRequest baseline;
    baseline.messages = std::move(run->previous);
    baseline.config = {usesEndpoint(run->settings) ? ModelProvider::Vllm : ModelProvider::Replay,
        run->settings.model, QUrl(run->settings.endpoint), run->settings.imageInputEnabled};
    baseline.approvedEndpoint = baseline.config.endpoint;
    if (run->attachesImage) {
        if (!imageRouteMatches(settings_, run->input) || !run->input.image || run->stop.token().isCancellationRequested()) {
            run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Image authorization changed before dispatch"));
            return;
        }
        baseline.image = ModelImage{run->input.image->content, run->input.image->mimeType, run->input.model,
                                    QUrl(run->input.endpoint)};
    }
    QVector<ports::Material> materials;
    QSet<QString> permitted;
    const bool enhanced = run->input.mode == "agent";
    for (const auto& turn : history) {
        if (turn.runId != run->admission.runId) continue;
        for (const auto& m : turn.materials) {
            materials.append({m.materialId, m.name, m.content, m.sha256});
            const bool allowed = !usesEndpoint(run->settings) || (m.allowModelSend && m.approvedEndpoint == run->input.endpoint);
            if (allowed) permitted.insert(m.materialId);
            if (enhanced) {
                if (run->acceptsMaterials) baseline.materialIds.append(m.materialId);
            }
            else {
                baseline.materials.append({m.name, QString::fromUtf8(m.content), allowed});
                if (allowed) run->answer->references.append(m.materialId);
            }
        }
    }
    baseline.messages.append({"user", run->input.prompt, {}, {}});
    const auto id = run->admission.runId;
    auto delta = [this, run](const QString& text) {
        if (run->settling || run->stop.token().isCancellationRequested()) return;
        run->draft += text;
        if (page_ && selected_ == run->admission.conversationId) page_->setStreamingDraft(run->draft);
    };
    std::function<bool()> skillAvailable;
    if (ports::isSkillPreset(run->presetId)) {
        skillAvailable = [catalog = presets_, preset = run->presetId] { return catalog->offers(preset); };
    }
    if (run->presetId == "skill-routing") {
        run->routing.decided = [this, weak = std::weak_ptr<Run>(run)](const QString& selected) {
            const auto run = weak.lock();
            if (!run || run->settling || run->stop.token().isCancellationRequested()) return;
            run->routedToken = selected;
            persistUpdate(run, selected.isEmpty() ? ports::PublicUpdate{"skill.direct","skill_direct", {}} :
                                                    ports::PublicUpdate{"skill.selected","skill_selected",selected});
        };
    }
    if (!run->searchScope.workspaceId.isEmpty()) {
        const bool searchSkill = run->input.workspaceSearchSkill.has_value();
        if (!searchSkill && fileSearch_.queryAvailable()) run->searchPatternBinding = fileSearch_.queryLifetime();
        if (!searchSkill && fileSearch_.readAvailable()) run->searchReadBinding = fileSearch_.readLifetime();
        const std::weak_ptr<Run> weak = run;
        auto current = [this, weak] {
            const auto active = weak.lock();
            return active && workspaceSearchCurrent(*active);
        };
        auto patternsCurrent = [this, weak] {
            const auto active = weak.lock();
            return active && active->searchPatternBinding &&
                !active->searchPatternBinding->isCancellationRequested() && fileSearch_.queryAvailable();
        };
        auto readCurrent = [this, weak] {
            const auto active = weak.lock();
            return active && active->searchReadBinding && !active->searchReadBinding->isCancellationRequested() && fileSearch_.readAvailable();
        };
        const bool admitted = current() && (searchSkill
            ? model_->admitWorkspaceSearchSkill(id, run->presetId, run->searchToolGeneration, std::move(baseline),
                                                run->searchScope, run->stop.token(), std::move(current))
            : model_->admitWorkspaceSearch(id, baseline, run->searchScope, run->stop.token(),
                                           std::move(current), std::move(patternsCurrent), std::move(readCurrent)));
        if (!admitted) {
            run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Workspace search scope unavailable"));
            return;
        }
    } else {
        model_->admit(id, baseline, run->acceptsMaterials ? materials : QVector<ports::Material>{},
                      run->acceptsMaterials ? permitted : QSet<QString>{}, run->stop.token(), run->presetId,
                      std::move(run->workflow), std::move(skillAvailable), std::move(run->routing), enhanced);
    }
    if (run->stop.token().isCancellationRequested()) {
        run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Cancelled"));
    } else if (run->planReviewScope) {
        run->planReviewDraft = std::make_shared<ports::PlanReviewDraft>();
        run->pending = planReviews_.prepare(run->planReviewGeneration, *run->planReviewScope,
                                            run->stop.token(), run->planReviewDraft);
    } else if (!enhanced) {
        run->pending = model_->generate({id, {}, {}, {}, run->stop.token()}, delta, run->direct);
    } else if (!agent_ || agentLifetime_.isCancellationRequested()) {
        run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::DependencyMissing, "Agent unavailable"));
    } else {
        QVector<ports::Material> descriptions;
        for (const auto& m : materials)
            if (baseline.materialIds.contains(m.id)) descriptions.append({m.id, m.name, {}, m.sha256});
        ports::RunInput input{id, run->input.prompt, baseline.materialIds, descriptions, run->stop.token()};
        auto updates = [this, run](const ports::PublicUpdate& event) { update(run, event); };
        if (!run->presetId.isEmpty() && (run->presetId != "materials" || presets_->available())) {
            run->pending = presets_->start(run->presetId, input, delta, updates, run->answer);
        } else {
            run->pending = agent_->invoke([input, run, delta, updates](ports::AgentPort& port) {
                return port.start(input, delta, updates, run->answer);
            });
        }
    }
}

bool SessionController::startScheduledWorkflow(const HistoryScheduledWorkflowAdmission& launch, qint64 expiresAtUtcMs, bool recurring)
{
    const auto& id = launch.admission.conversationId;
    if (stopping_ || !schedules_.available(recurring) || launch.admission.replayed || launch.input.materials.size() != 1 ||
        runs_.contains(id) || admitting_.contains(id) || goalAgent_.busyFor(id) || planReviews_.busyFor(id) ||
        userQuestions_.busyFor(id) || userQuestions_.waitingFor(id) || workflowBusyFor(id)) return false;
    auto run = std::make_shared<Run>();
    run->admission = launch.admission;
    run->input = launch.input;
    run->settings = settings_;
    run->presetId = launch.input.presetId;
    run->scheduledExpiry = expiresAtUtcMs;
    run->scheduledBinding = schedules_.binding(recurring);
    run->scheduledRecurring = recurring;
    if (!scheduledWorkflowCurrent(*run)) return false;
    run->workflow.taskId = launch.admission.taskId;
    run->workflow.runs.insert(launch.admission.runId);
    run->workflow.permissionCurrent = [this, weak = std::weak_ptr<Run>(run)] {
        const auto active = weak.lock();
        return active && scheduledWorkflowCurrent(*active);
    };
    HistoryTurn turn;
    turn.runId = launch.admission.runId;
    turn.materials = launch.input.materials;
    runs_.insert(id, run);
    if (selected_ == id) load(id);
    dispatch(run, {turn});
    return true;
}

HistoryMaterial SessionController::scheduledWorkflowSnapshot(const QString& path, const QString& endpoint) const
{
    return snapshot(path, true, endpoint);
}

bool SessionController::scheduledWorkflowCurrent(const Run& run) const
{
    return open_ && !stopping_ && schedules_.bindingCurrent(run.scheduledRecurring, run.scheduledBinding) &&
           run.scheduledExpiry > QDateTime::currentMSecsSinceEpoch() && !run.stop.token().isCancellationRequested() &&
           settings_.provider == run.input.provider && settings_.model == run.input.model &&
           settings_.endpoint == run.input.endpoint && agent_ && !agentLifetime_.isCancellationRequested();
}

bool SessionController::hasScheduledWorkflowRun(const QString& conversation, const QString& id) const
{
    const auto run = runs_.value(conversation);
    return run && run->scheduledExpiry && run->admission.runId == id && !run->settling;
}

void SessionController::cancelScheduledWorkflowRun(const QString& conversation, const QString& id)
{
    if (hasScheduledWorkflowRun(conversation, id)) {
        runs_.value(conversation)->stop.requestCancel();
        render();
    }
}

void SessionController::update(const std::shared_ptr<Run>& run, const ports::PublicUpdate& event)
{
    if (event.kind.startsWith("workspace_review") || event.kind.startsWith("workspace_search") ||
        event.kind == "skill_selected" || event.kind == "skill_direct" ||
        event.id == "skill.selected" || event.id == "skill.direct") return;
    if (event.kind.startsWith("decision_") || event.id.startsWith("llm.decision/")) return;
    auto canonical = event;
    if (event.kind == "delegation_started" || event.kind == "delegation_completed") {
        const QString expected = event.kind == "delegation_started" ? "delegation.started" : "delegation.completed";
        if (run->presetId != "delegated-review" || event.id != expected ||
            event.text != ports::delegatedReviewChildId(run->admission.runId)) return;
    }
    if (event.kind == "skill_activated" || event.id == "skill.activated") {
        const auto expected = run->presetId == "skill-routing" ? run->routedToken : run->presetId;
        if (event.kind != "skill_activated" || event.id != "skill.activated" ||
            !ports::isSkillPreset(expected) || event.text != expected) return;
    }
    if (event.kind == "agent_preset") {
        for (const auto& preset : presets_->choices())
            if (preset.id == event.text) { canonical.text = preset.label; break; }
    }
    if (event.kind == "approval_requested") {
        const bool search = usesWorkspaceSearch(run->presetId);
        canonical.text = run->approvalScopes.value(event.id);
        if (canonical.text.isEmpty()) canonical.text = search ? model_->workspaceSearchApprovalLabel(run->admission.runId, event.id) :
                                                               model_->materialApprovalLabel(run->admission.runId, event.id);
        if (canonical.text.isEmpty()) {
            run->stop.requestCancel();
            showError(search ? tr("无法核实本次检索范围") : tr("无法核实本次读取的资料范围"));
            return;
        }
        run->approvalScopes.insert(event.id, canonical.text);
    }
    persistUpdate(run, std::move(canonical));
}
void SessionController::persistUpdate(const std::shared_ptr<Run>& run, ports::PublicUpdate event)
{
    lane_.post([this, run, event = std::move(event)](HistoryLane::Storage& db) {
        const bool inserted = db->appendPublicEvent(run->admission.runId, event.id, event.kind, event.text);
        const bool scheduledApproval = run->scheduledExpiry && event.kind == "approval_requested";
        bool allowed = false;
        if (inserted && scheduledApproval && event.id == "workflow-read" && run->input.materials.size() == 1 &&
            !run->stop.token().isCancellationRequested()) {
            const auto& material = run->input.materials.front();
            allowed = db->recordScheduledWorkflowRead(run->admission, {run->input.provider, run->input.model, run->input.endpoint},
                material.materialId, material.sha256, event.text, QDateTime::currentMSecsSinceEpoch());
        }
        return [this, run, event, inserted, scheduledApproval, allowed] {
            if (!inserted || runs_.value(run->admission.conversationId) != run) return;
            if (scheduledApproval) {
                if (allowed && scheduledWorkflowCurrent(*run)) dispatchDecision(run, event.id, true);
                else run->stop.requestCancel();
            } else if (event.kind == "approval_requested" && !run->settling && !run->stop.token().isCancellationRequested()) {
                const auto& id = run->admission.runId;
                const bool canRetain = fileSearch_.readArtifactAvailable() && run->presetId == ports::workspaceSearchPreset &&
                    model_->workspaceReadApproval(id, event.id);
                run->approval = {event.id, tr("允许本次操作？"), event.text, id, canRetain};
            }
            if (selected_ == run->admission.conversationId) load(selected_);
        };
    }, [this, run](const QString& error) { run->stop.requestCancel(); showError(error); });
}

void SessionController::decide(const QString& action, bool allow, bool retainOriginal)
{
    if (goalAgent_.decideSearch(action, allow)) return;
    const auto run = runs_.value(selected_);
    if (!run || !agent_ || agentLifetime_.isCancellationRequested() || run->approval.id != action ||
        run->approval.runId != run->admission.runId) return;
    const bool searchSkill = run->input.workspaceSearchSkill.has_value();
    if (searchSkill && !workspaceSearchCurrent(*run)) {
        run->approval = {};
        run->stop.requestCancel();
        showError(tr("本次检索许可已失效"));
        render();
        return;
    }
    retainOriginal = retainOriginal && allow;
    auto scope = run->approval.detail;
    if (retainOriginal) {
        if (!run->approval.canRetainReadArtifact || !fileSearch_.readArtifactAvailable() ||
            !model_->workspaceReadApproval(run->admission.runId, action)) return;
        run->readArtifactLifetime = fileSearch_.readArtifactLifetime();
        scope += tr("\n已批准在本地留存符合容量条件的原文。");
    }
    run->approval = {};
    render();
    lane_.post([this, run, action, allow, scope, retainOriginal, searchSkill](HistoryLane::Storage& db) {
        const auto id = run->admission.runId;
        const auto kind = allow ? QStringLiteral("decision_allowed") : QStringLiteral("decision_denied");
        const bool inserted = searchSkill ? !run->stop.token().isCancellationRequested() &&
            !run->searchToolBinding.isCancellationRequested() && db->recordWorkspaceSearchSkillDecision(
                run->admission, run->searchScope, run->presetId, action, allow, scope) :
            db->appendPublicEvent(id, "llm.decision/" + action, kind, scope);
        return [this, run, action, allow, inserted, retainOriginal, searchSkill] {
            if (inserted) dispatchDecision(run, action, allow, retainOriginal);
            else if (searchSkill) {
                run->stop.requestCancel();
                showError(tr("本次检索许可已失效"));
            }
        };
    }, [this, run](const QString& reason) { run->stop.requestCancel(); showError(reason); });
}

void SessionController::dispatchDecision(const std::shared_ptr<Run>& run, const QString& action, bool allow, bool retainOriginal)
{
    if (run->settling || run->stop.token().isCancellationRequested() || !agent_ ||
        agentLifetime_.isCancellationRequested()) return;
    const auto id = run->admission.runId;
    if (retainOriginal && (run->readArtifactLifetime.isCancellationRequested() || !fileSearch_.readArtifactAvailable() ||
        selected_ != run->admission.conversationId || !model_->workspaceReadApproval(id, action))) {
        run->stop.requestCancel();
        showError(tr("本次原文留存许可已失效"));
        return;
    }
    const auto approve = [this, run, id, action, retainOriginal](bool decision) {
        return usesWorkspaceSearch(run->presetId) ? model_->approveWorkspaceSearch(id, action, decision, decision && retainOriginal) :
                                                            model_->approveMaterial(id, action, decision);
    };
    if (!approve(allow) && allow) {
        run->stop.requestCancel();
        showError(tr("该操作许可已失效"));
        return;
    }
    bool accepted = false;
    const auto result = agent_->withService([&](ports::AgentPort& port) { accepted = port.answer(id, action, allow); });
    if (!result.hasValue() || !accepted) {
        approve(false);
        run->stop.requestCancel();
        showError(tr("此审批已失效"));
    }
    if (selected_ == run->admission.conversationId) load(selected_);
}

void SessionController::cancelReviewFor(const QString& conversation)
{
    for (const auto& run : {runs_.value(conversation), admitting_.value(conversation)})
        if (run && run->review) run->review->stop.requestCancel();
}

void SessionController::revokeWorkspaceSearch(const QString& workspace, const QString& conversation)
{
    auto revoke = [&](const auto& active) {
        for (const auto& run : active) {
            const auto& scope = run->searchScope;
            const auto& id = run->admission.conversationId.isEmpty() ? run->input.conversationId : run->admission.conversationId;
            if (scope.workspaceId.isEmpty() || (!workspace.isEmpty() && scope.workspaceId != workspace) ||
                (!conversation.isEmpty() && id != conversation)) continue;
            run->approval = {};
            run->stop.requestCancel();
        }
    };
    revoke(runs_);
    revoke(admitting_);
}

bool SessionController::workspaceSearchCurrent(const Run& run) const
{
    const auto& scope = run.searchScope;
    if (scope.workspaceId.isEmpty() || !open_ || stopping_ || filter_.archived ||
        run.stop.token().isCancellationRequested() || !agent_ || agentLifetime_.isCancellationRequested() ||
        run.searchAgentBinding.isCancellationRequested() || run.searchBinding.isCancellationRequested() ||
        run.searchFilesBinding.isCancellationRequested() || !presets_->offers(run.presetId) ||
        !fileSearch_.available() || !files_.available() || files_.changingRoot(scope.workspaceId) ||
        !usesEndpoint(run.settings) || !isLocalModelEndpoint(QUrl(run.settings.endpoint)) ||
        run.settings.provider != settings_.provider || run.settings.endpoint != settings_.endpoint || run.settings.model != settings_.model)
        return false;
    if (run.input.workspaceSearchSkill && (run.searchToolGeneration.isEmpty() || run.searchToolBinding.isCancellationRequested() ||
        run.searchToolGeneration != fileSearch_.literalToolGeneration())) return false;
    return std::any_of(workspaces_.cbegin(), workspaces_.cend(), [&](const HistoryWorkspace& workspace) {
        return workspace.id == scope.workspaceId && workspace.rootPath == scope.root.path && workspace.rootIdentity == scope.root.identity;
    });
}

void SessionController::revokeQuestionScope(const QString& conversation, const QString& workspace)
{
    for (const auto& run : admitting_) {
        if (run->presetId == userQuestionPreset &&
            ((!conversation.isEmpty() && run->input.conversationId == conversation) ||
             (!workspace.isEmpty() && run->questionWorkspace == workspace)))
            run->stop.requestCancel();
    }
    if (!conversation.isEmpty()) userQuestions_.stopFor(conversation);
    if (!workspace.isEmpty()) userQuestions_.stopForWorkspace(workspace);
}

void SessionController::cancelSelected()
{
    planReviews_.cancelFor(selected_);
    userQuestions_.stopFor(selected_);
    workflows_.cancelFor(selected_);
    teamText_.cancelFor(selected_);
    if (teamText_.busyFor(selected_)) render();
    goalAgent_.revoke(selected_);
    if (const auto pending = admitting_.value(selected_)) pending->stop.requestCancel();
    auto run = runs_.value(selected_);
    if (!run) return;
    if (run->review) run->review->stop.requestCancel();
    if (run->planReviewScope) run->stop.requestCancel();
    if (run->settling) { render(); return; }
    run->stop.requestCancel();
    run->approval = {};
    lane_.post([run](HistoryLane::Storage& db) {
        db->requestCancel(run->admission.runId); return HistoryLane::Delivered{};
    }, [this](const QString& error) { showError(error); });
    render();
}

void SessionController::attachAgent(pr::ServiceRef<ports::AgentPort> agent, pr::CancellationToken token)
{
    agent_ = std::move(agent); agentLifetime_ = token; render();
}
void SessionController::detachAgent()
{
    if (agent_) model_->invalidateContextMeasurements();
    agent_.reset();
    for (const auto& run : runs_) if (run->input.mode == "agent" && !run->planReviewScope) run->stop.requestCancel();
    render();
}

void SessionController::finish(const std::shared_ptr<Run>& run)
{
    run->settling = true;
    const auto result = run->pending->tryResult();
    auto outcome = HistoryOutcome::Completed;
    QString text = run->input.mode == "agent" ? run->answer->text : run->direct->text;
    if (run->stop.token().isCancellationRequested() || (!result->hasValue() && result->error().code == pr::ErrorCode::OperationCancelled)) {
        outcome = HistoryOutcome::Cancelled; text = tr("已停止");
    } else if (!result->hasValue()) {
        outcome = HistoryOutcome::Failed; text = QString::fromStdString(result->error().message);
    } else if (run->planReviewScope) {
        const auto& scope = *run->planReviewScope;
        const auto& draft = *run->planReviewDraft;
        if (!planReviews_.current(run->planReviewGeneration)) {
            outcome = HistoryOutcome::Cancelled; text = tr("计划审核插件已变更。");
        } else if (draft.scope.historyId != scope.historyId || draft.scope.conversationId != scope.conversationId ||
                   draft.scope.workspaceId != scope.workspaceId || draft.scope.runId != scope.runId ||
                   ports::planReviewDigest(draft).isEmpty()) {
            outcome = HistoryOutcome::Failed; text = tr("计划草案未通过本轮核验。");
        }
    } else if (run->presetId == "skill-routing" && !model_->matchesRoutedAnswer(run->admission.runId, *run->answer)) {
        outcome = HistoryOutcome::Failed; text = tr("自动选择技能的回答未通过本轮核验");
    } else if (run->input.workspaceSearchSkill && !model_->matchesWorkspaceSearchSkillAnswer(run->admission.runId, *run->answer)) {
        outcome = HistoryOutcome::Failed; text = tr("检索技能的报告未通过本轮核验");
    }
    if (outcome == HistoryOutcome::Completed && !run->searchScope.workspaceId.isEmpty()) {
        if (const auto search = model_->workspaceSearchResult(run->admission.runId))
            run->searchMetadata = ui::workspaceSearchMetadata(search->scope, search->action.query, search->matches);
        else if (const auto query = model_->workspaceQueryResult(run->admission.runId))
            run->searchMetadata = ui::workspaceQueryMetadata(query->scope, query->action.query, query->matches);
        if (!run->input.workspaceSearchSkill && !run->searchMetadata.isEmpty()) {
            if (!run->readArtifactLifetime.isCancellationRequested())
                run->retainedRead = model_->retainedWorkspaceRead(run->admission.runId);
            if (const auto key = model_->workspaceSearchArtifactKey(run->admission.runId)) {
                if (const auto artifact = fileSearch_.openArtifact(*key))
                    run->searchArtifact = HistoryWorkspaceSearchReference{*key, artifact->sha256};
            }
        }
    }
    auto usage = model_->usage(run->admission.runId);
    usage.completedCalls += run->summaryUsage.completedCalls;
    usage.reportedCalls += run->summaryUsage.reportedCalls;
    usage.inputTokens += run->summaryUsage.inputTokens;
    usage.outputTokens += run->summaryUsage.outputTokens;
    usage.totalTokens += run->summaryUsage.totalTokens;
    model_->release(run->admission.runId);
    if (run->review && outcome == HistoryOutcome::Completed) {
        fileReview_.end(run->review, [this, run, outcome, text, usage](auto report) {
            settle(run, outcome, text, usage, std::move(report));
        });
    } else settle(run, outcome, text, usage, {});
}
void SessionController::settle(const std::shared_ptr<Run>& run, HistoryOutcome outcome, QString text, ModelUsage usage,
                               std::shared_ptr<ports::WorkspaceReviewReport> report)
{
    lane_.post([this, run, outcome, text, usage, report = std::move(report)](HistoryLane::Storage& db) mutable {
        bool savedPlanReview = false;
        if (outcome == HistoryOutcome::Completed && run->planReviewScope) {
            savedPlanReview = !run->stop.token().isCancellationRequested() && !run->planReviewLifetime.isCancellationRequested() &&
                db->savePlanReviewDraft(run->admission, *run->planReviewDraft, usage);
            if (!savedPlanReview) {
                outcome = HistoryOutcome::Cancelled;
                text = tr("计划草案的会话范围已失效。");
            }
        }
        const bool skillRetired = run->input.workspaceSearchSkill && (run->searchToolBinding.isCancellationRequested() ||
            run->searchBinding.isCancellationRequested() || run->searchFilesBinding.isCancellationRequested() ||
            run->searchAgentBinding.isCancellationRequested());
        if (!run->searchScope.workspaceId.isEmpty() && (run->stop.token().isCancellationRequested() || skillRetired)) {
            outcome = HistoryOutcome::Cancelled;
            text = tr("已停止");
        }
        QString metadata;
        if (run->review) {
            const auto& scope = run->review->scope;
            if (run->review->stop.token().isCancellationRequested() ||
                db->conversation(run->admission.conversationId).value_or(HistoryConversation{}).workspaceId != scope.workspace ||
                !db->workspaceRootMatches(scope.workspace, scope.root.path, scope.root.identity)) report.reset();
            metadata = WorkspaceReviewConnection::metadata(report, run->review->startedAt, run->review->endedAt);
        }
        const auto references = outcome == HistoryOutcome::Completed ? run->answer->references : QStringList{};
        QString searchMetadata;
        if (outcome == HistoryOutcome::Completed && !run->searchMetadata.isEmpty()) {
            const auto& scope = run->searchScope;
            const auto conversation = db->conversation(run->admission.conversationId);
            if (conversation && !conversation->archived && conversation->workspaceId == scope.workspaceId &&
                db->workspaceRootMatches(scope.workspaceId, scope.root.path, scope.root.identity))
                searchMetadata = run->searchMetadata;
        }
        const auto searchArtifact = searchMetadata.isEmpty() ? std::nullopt : run->searchArtifact;
        std::optional<HistoryWorkspaceReadReference> readArtifact;
        if (!searchMetadata.isEmpty() && run->retainedRead && !run->readArtifactLifetime.isCancellationRequested()) {
            const auto& retained = *run->retainedRead;
            readArtifact = HistoryWorkspaceReadReference{db->reminderScope(), retained.selection.scope.workspaceId,
                retained.selection.relativeFile, ports::workspaceSearchScopeDigest(retained.selection.scope), retained.key};
        }
        if (!savedPlanReview && !db->finish(run->admission.runId, run->admission.attemptId, outcome, text, references, usage, metadata,
                                           searchMetadata, searchArtifact, readArtifact)) {
            if (!run->input.workspaceSearchSkill) throw std::runtime_error("The public history rejected the run settlement.");
            outcome = HistoryOutcome::Cancelled;
            db->finish(run->admission.runId, run->admission.attemptId, outcome, tr("检索技能的会话许可已失效。"), {}, usage);
        }
        return [this, run, report, outcome] {
            publishRunDiagnostic(run->admission, outcome);
            fileReview_.remember(run->admission.runId, report);
            runs_.remove(run->admission.conversationId);
            load(selected_);
            if (run->input.allowAutomaticTitle) {
                if (outcome == HistoryOutcome::Completed && !run->stop.token().isCancellationRequested())
                    requestConversationTitle(run->admission, run->input.model, run->input.endpoint);
                else
                    titleJobs_.remove(run->admission.conversationId);
            }
        };
    }, [this, run](const QString& error) {
        runs_.remove(run->admission.conversationId);
        if (run->input.allowAutomaticTitle) titleJobs_.remove(run->admission.conversationId);
        for (const auto& active : runs_) active->stop.requestCancel();
        for (auto& title : titleJobs_) title.stop.requestCancel();
        cancelHistorySearch();
        if (page_) page_->closeHistorySearch();
        open_ = false; showError(error); render();
    });
}

void SessionController::poll()
{
    reminders_.pollProposal();
    summaries_.poll();
    if (!stopping_ && lifetime_.isCancellationRequested()) stop();
    if (agent_ && agentLifetime_.isCancellationRequested()) detachAgent();
    if (page_ && !stopping_ && (!searchPresetPoll_.isValid() || searchPresetPoll_.hasExpired(300))) {
        searchPresetPoll_.start();
        // The Agent may add presets when its own optional Harness binding settles.
        if (observedLiteralGeneration_ != fileSearch_.literalToolGeneration() ||
            (observeSearchPresets_ && observedSearchPresets_ != workspaceSearchPresetIds(presets_->choices()))) render();
    }
    goalAgent_.poll();
    workflows_.pollExpiry();
    pollTeamBoard();
    for (const auto& run : admitting_.values()) pollCompaction(run);
    for (const auto& run : runs_.values()) {
        if (run->scheduledExpiry && !scheduledWorkflowCurrent(*run)) run->stop.requestCancel();
        if (run->planReviewScope && !planReviews_.current(run->planReviewGeneration)) run->stop.requestCancel();
        if (!run->searchScope.workspaceId.isEmpty() && !workspaceSearchCurrent(*run)) run->stop.requestCancel();
        if (run->review && run->stop.token().isCancellationRequested()) run->review->stop.requestCancel();
        if (!run->settling && run->pending && run->pending->isReady()) finish(run);
    }
    if (stopping_ && !closingLane_ && runs_.isEmpty() && admitting_.isEmpty() && !files_.busy() && !fileSearch_.busy() && !fileMedia_.busy() && !reminders_.busy() && !summaries_.busy() && !goalAgent_.busy() && !planReviews_.busy() && !userQuestions_.busy() && !workflows_.busy() && !teamText_.busy() && !teamBoard_.busy() && !schedules_.busy()) {
        closingLane_ = true;
        model_->shutdown().thenOn(scheduler_, [this](const pr::Result<void>& modelResult) {
            if (!modelResult.hasValue()) { stopped_.reject(modelResult.error()); return; }
            lane_.close().thenOn(scheduler_, [this](const pr::Result<void>& result) {
                timer_.stop();
                if (result.hasValue()) stopped_.resolve(); else stopped_.reject(result.error());
            });
        });
    }
}

ports::Task SessionController::stop()
{
    if (stopping_) return stopped_.task();
    stopping_ = true;
    model_->invalidateContextMeasurements();
    cancelHistorySearch();
    cancelDirectoryCandidates();
    goalAgent_.detach();
    goalAgent_.detachControl();
    goalAgent_.detachSearchRound();
    goalAgent_.detachSearchTool();
    planReviews_.detach();
    userQuestions_.detach();
    workflows_.detach();
    teamText_.detach();
    teamBoard_.select({}, false, {});
    teamBoard_.detach();
    reminders_.stop();
    schedules_.stop();
    if (page_) {
        page_->closeHistorySearch();
        page_->closeDelegatedReview();
        page_->closeDeliverables();
        page_->closeHistoryImage();
        page_->closeConversationStatistics();
        page_->setFileScope({}, {}, false);
    }
    fileBrowser_.detach();
    fileReview_.detach();
    fileMedia_.detach();
    fileSearch_.detach();
    fileSearch_.detachQuery();
    fileSearch_.detachRead();
    fileSearch_.detachArtifact();
    files_.detach();
    for (const auto& run : admitting_) run->stop.requestCancel();
    for (auto& title : titleJobs_) title.stop.requestCancel();
    summaries_.closeDialog();
    for (const auto& run : runs_) run->stop.requestCancel();
    timer_.start();
    return stopped_.task();
}
}
