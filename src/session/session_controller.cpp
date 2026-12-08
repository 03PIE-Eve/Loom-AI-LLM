#include "session_controller.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QSettings>
#include <QTextCodec>
#include <QUuid>
#include <algorithm>
#include <stdexcept>

namespace loom_ai {
namespace ui = loom::ai::ui;
namespace pr = plugin_runtime;
namespace {
HistoryMaterial snapshot(const QString& path, bool allowed, const QString& endpoint)
{
    constexpr qint64 limit = 4 * 1024 * 1024;
    QFile file(path);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot open the selected material.");
    auto bytes = file.read(limit + 1);
    if (file.error() != QFile::NoError || bytes.size() > limit)
        throw std::runtime_error("Cannot read this material (4 MiB limit).");
    QTextCodec::ConverterState state;
    auto text = QTextCodec::codecForName("UTF-8")->toUnicode(bytes.constData(), bytes.size(), &state);
    if (state.invalidChars || state.remainingChars || text.contains(QChar::Null))
        throw std::runtime_error("Select a UTF-8 text or Markdown file.");
    return {QFileInfo(file).fileName(), bytes, allowed, allowed ? endpoint : QString{}, {}, {}};
}

QString prefsFile(const QString& directory) { return QDir(directory).filePath("models.ini"); }
bool usesEndpoint(const ui::ModelSettings& settings) { return settings.provider == "vllm"; }

QString activityTitle(const QString& kind)
{
    static const QHash<QString, QString> titles{
        {"approval_requested", QObject::tr("等待读取审批")}, {"tool_completed", QObject::tr("资料读取完成")},
        {"tool_denied", QObject::tr("已拒绝读取")}, {"tool_cancelled", QObject::tr("读取已取消")},
        {"tool_failed", QObject::tr("资料读取失败")}, {"tool_unavailable", QObject::tr("读取服务不可用")},
        {"decision_allowed", QObject::tr("用户允许本次读取")}, {"decision_denied", QObject::tr("用户拒绝本次读取")},
        {"agent_preset", QObject::tr("本轮 Agent 预设")}
    };
    return titles.value(kind, kind);
}
}

struct SessionController::Run {
    HistoryAdmission admission;
    HistorySubmission input;
    Settings settings;
    QString presetId;
    QVector<ModelMessage> previous;
    pr::CancellationSource stop;
    QString draft;
    ui::Approval approval;
    QHash<QString, QString> approvalScopes;
    std::optional<ports::Task> pending;
    std::shared_ptr<ports::AgentReply> answer = std::make_shared<ports::AgentReply>();
    std::shared_ptr<ports::ModelReply> direct = std::make_shared<ports::ModelReply>();
    bool settling = false;
};

SessionController::SessionController(QString directory, std::shared_ptr<ModelDispatch> model)
    : model_(model ? std::move(model) : std::make_shared<ModelDispatch>()),
      presets_(std::make_shared<PresetConnection>([this] { render(); })),
      scheduler_(std::make_shared<pr::qt::QtScheduler>(this))
{
    timer_.setInterval(20);
    connect(&timer_, &QTimer::timeout, this, [this] { poll(); });
    if (!directory.isEmpty()) openDirectory(directory);
}

void SessionController::bindTo(pr::CancellationToken token)
{
    lifetime_ = token;
    timer_.start();
}

std::unique_ptr<QWidget> SessionController::createPage()
{
    auto view = std::make_unique<View>();
    page_ = view.get();
    connect(page_, &View::openHistoryRequested, this, [this] {
        if (!page_ || stopping_) return;
        auto dir = QFileDialog::getExistingDirectory(page_, tr("选择会话历史目录"), directory_);
        if (!dir.isEmpty()) openDirectory(dir);
    });
    connect(page_, &View::sessionRequested, this, [this](const QString& id) { load(id); });
    connect(page_, &View::newSessionRequested, this, [this] { load({}); });
    connect(page_, &View::renameSessionRequested, this, [this](const QString& id, const QString& title) {
        catalog({CatalogAction::Rename, id, title, false});
    });
    connect(page_, &View::pinSessionRequested, this, [this](const QString& id, bool enabled) {
        catalog({CatalogAction::Pin, id, {}, enabled});
    });
    connect(page_, &View::archiveSessionRequested, this, [this](const QString& id, bool enabled) {
        catalog({CatalogAction::Archive, id, {}, enabled});
    });
    connect(page_, &View::catalogFilterRequested, this, [this](const QString& title, bool archived) {
        filter_ = {title, archived}; catalog({});
    });
    connect(page_, &View::branchRequested, this, [this](const QString& id) { catalog({CatalogAction::Branch, id}); });
    connect(page_, &View::retryRequested, this, &SessionController::retry);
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
    connect(page_, &View::sendRequested, this, &SessionController::submit);
    connect(page_, &View::stopRequested, this, &SessionController::cancelSelected);
    connect(page_, &View::modelSettingsRequested, this, &SessionController::saveSettings);
    connect(page_, &View::approvalRequested, this, &SessionController::decide);
    render();
    return view;
}

void SessionController::openDirectory(const QString& directory)
{
    if (open_ || opening_ || stopping_ || !runs_.isEmpty() || !admitting_.isEmpty()) return;
    opening_ = true;
    lane_.post([this, directory](HistoryLane::Storage& db) {
        db.reset();
        db = std::make_unique<HistoryStore>(directory);
        auto conversations = db->conversations();
        QSettings prefs(prefsFile(directory), QSettings::IniFormat);
        Settings settings;
        settings.provider = prefs.value("provider", "vllm").toString();
        settings.model = prefs.value("model", "qwen35-4b").toString();
        settings.endpoint = prefs.value("endpoint", defaultVllmEndpoint().toString()).toString();
        settings.hasApiKey = hasModelCredential(QUrl(settings.endpoint));
        return [this, directory, settings, conversations] {
            opening_ = false;
            if (stopping_) return;
            open_ = true;
            directory_ = directory;
            settings_ = settings;
            conversations_ = conversations;
            load(conversations.isEmpty() ? QString{} : conversations.first().id);
        };
    }, [this](const QString& reason) { opening_ = false; showError(reason); render(); });
}

void SessionController::saveSettings(QString provider, QString model, QString endpoint, const QString& key, bool clearKey)
{
    if (!open_ || stopping_) return;
    if (provider != "vllm" && provider != "replay") { showError(tr("未知模型提供方")); return; }
    if (endpoint.trimmed().isEmpty()) endpoint = defaultVllmEndpoint().toString();
    QUrl url(endpoint);
    if (provider == "vllm" && (model.trimmed().isEmpty() || !isLocalModelEndpoint(url))) {
        showError(tr("请填写本地模型名称和完整的回环 HTTP 或 HTTPS 对话端点")); return;
    }
    QString error;
    if (clearKey) error = clearModelCredential(url);
    else if (!key.isEmpty()) error = saveModelCredential(url, key);
    if (!error.isEmpty()) { showError(error); return; }
    QSettings prefs(prefsFile(directory_), QSettings::IniFormat);
    prefs.setValue("provider", provider);
    prefs.setValue("model", model.trimmed());
    prefs.setValue("endpoint", url.toString());
    prefs.sync();
    if (prefs.status() != QSettings::NoError) { showError(tr("无法保存模型设置")); return; }
    settings_ = {provider, model.trimmed(), url.toString(), hasModelCredential(url)};
    lastError_.clear();
    render();
}

void SessionController::load(const QString& id)
{
    if (!open_ || stopping_) return;
    historyReady_ = false;
    if (selected_ != id) {
        selected_ = id;
        turns_.clear(); events_.clear(); lastError_.clear(); selectedPreset_.clear(); statistics_ = {};
    }
    render();
    const auto generation = ++refresh_;
    lane_.post([this, id, generation, filter = filter_](HistoryLane::Storage& db) {
        auto conversations = db->searchConversations(filter.title, filter.archived);
        auto turns = id.isEmpty() ? QVector<HistoryTurn>{} : db->turns(id);
        auto events = id.isEmpty() ? QVector<HistoryEvent>{} : db->eventsAfter(id, 0);
        auto stats = id.isEmpty() ? ConversationStatistics{} : db->statistics(id);
        return [this, generation, conversations, turns, events, stats] {
            if (stopping_ || generation != refresh_) return;
            historyReady_ = true;
            conversations_ = conversations; turns_ = turns; events_ = events;
            statistics_ = stats;
            for (const auto& entry : conversations_)
                if (entry.id == selected_) selectedPreset_ = entry.preferredPreset;
            render();
        };
    }, [this, generation](const QString& reason) { if (generation == refresh_) showError(reason); });
}

void SessionController::catalog(const CatalogCommand& command)
{
    if (!open_ || stopping_) return;
    const auto generation = ++refresh_;
    lane_.post([this, command, filter = filter_, generation](HistoryLane::Storage& db) {
        auto result = applyCatalog(*db, filter, command);
        return [this, result, generation, command] {
            if (stopping_ || generation != refresh_) return;
            conversations_ = result.conversations;
            QString next = selected_;
            if (command.action == CatalogAction::Branch) next = result.branchedConversationId;
            if (command.action == CatalogAction::Archive && command.id == selected_) next.clear();
            load(next);
        };
    }, [this](const QString& error) { showError(error); });
}

void SessionController::render()
{
    if (!page_) return;
    QVector<ui::SessionSummary> sessions;
    for (const auto& item : conversations_) sessions.append({item.id, item.title, runs_.contains(item.id), item.pinned, item.archived});
    page_->setSessions(sessions, selected_);
    page_->setModelSettings(settings_);
    page_->setHistoryRequired(!open_);
    page_->setHistoryLoading(open_ && !historyReady_);
    page_->setAgentAvailable(agent_.has_value() && !agentLifetime_.isCancellationRequested());
    QVector<ui::PresetChoice> choices;
    for (const auto& preset : presets_->choices()) choices.append({preset.id, preset.label});
    page_->setPresets(choices, selected_.isEmpty() ? draftPreset_ : selectedPreset_);
    auto run = runs_.value(selected_);
    QVector<ui::Message> messages;
    for (const auto& turn : turns_) {
        ui::Message prompt{ui::Message::Kind::User, turn.prompt, {}, {}};
        for (const auto& item : turn.materials) prompt.references.append({item.name, QString::fromUtf8(item.content), item.materialId});
        messages.append(prompt);
        for (const auto& event : events_) {
            if (event.runId != turn.runId) continue;
            if (event.kind == "agent_preset") {
                const auto label = event.text == "analysis" ? tr("仅分析消息") :
                                   event.text == "materials" ? tr("按需读取资料") : event.text;
                messages.append({ui::Message::Kind::Tool, activityTitle(event.kind), label, {}});
            } else if (event.kind.startsWith("tool_") || event.kind.startsWith("approval_") || event.kind.startsWith("decision_")) {
                messages.append({ui::Message::Kind::Tool, activityTitle(event.kind), event.text, {}});
            }
        }
        if (turn.status == "completed") {
            ui::Message answer{ui::Message::Kind::Assistant, turn.text, {}, {}};
            answer.runId = turn.runId;
            for (const auto& event : events_) {
                if (event.runId != turn.runId || event.kind != "reference") continue;
                for (const auto& m : turn.materials)
                    if (m.materialId == event.text) answer.references.append({m.name, QString::fromUtf8(m.content), m.materialId});
            }
            messages.append(answer);
        } else if (turn.status != "running" && turn.status != "cancelling") {
            messages.append({ui::Message::Kind::System, turn.status, turn.text, {}, {}, turn.taskId});
        }
    }
    page_->setTranscript(messages, run ? run->draft : QString{});
    page_->setRunState(bool(run) || admitting_.contains(selected_), run && run->stop.token().isCancellationRequested());
    page_->setApproval(run ? run->approval : ui::Approval{});
    QString status = lastError_;
    if (status.isEmpty() && statistics_.usage.completedCalls) {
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
                               const QString& submissionId, const QString& presetId)
{
    const QString before = selected_;
    auto reject = [&](const QString& why = {}) {
        if (page_) page_->rejectSend(before, submissionId);
        if (!why.isEmpty()) showError(why);
    };
    if (submissionId.isEmpty() || stopping_ || !open_ || !historyReady_ || text.trimmed().isEmpty() ||
        runs_.contains(before) || admitting_.contains(before)) return reject();
    if (agentMode && (!agent_ || agentLifetime_.isCancellationRequested())) {
        return reject(tr("Agent 当前不可用。请选择直接问答或重新启用插件。"));
    }
    const auto excerpt = page_ ? page_->submittedExcerpt(before, submissionId) : ui::HistoryExcerpt{};
    const bool withExcerpt = !excerpt.runId.isEmpty();
    const bool withMaterial = withExcerpt || !path.isEmpty();
    if (withExcerpt && !path.isEmpty()) return reject(tr("每次可选择一个文件或一段历史回答"));
    if (agentMode && presetId == "analysis" && withMaterial) return reject(tr("仅分析消息预设只接收本轮文字"));
    if (usesEndpoint(settings_) && withMaterial && !upload) return reject(tr("请确认本轮材料的发送范围"));
    auto run = std::make_shared<Run>();
    run->input = {before, submissionId, text, settings_.provider, settings_.model,
        usesEndpoint(settings_) ? settings_.endpoint : QStringLiteral("local:replay"), {}, agentMode ? "agent" : "direct"};
    run->settings = settings_;
    run->presetId = presetId;
    run->input.presetId = presetId;
    if (withExcerpt) {
        const auto source = std::find_if(turns_.cbegin(), turns_.cend(), [&](const HistoryTurn& turn) {
            return turn.runId == excerpt.runId && turn.status == "completed";
        });
        const auto content = source == turns_.cend() ? QString{} : excerpt.textFrom(source->text);
        if (content.isEmpty()) return reject(tr("这段历史引用已失效，请重新选择"));
        const auto bytes = content.toUtf8();
        if (bytes.size() > 4 * 1024 * 1024) return reject(tr("请选择不超过 4 MiB 的历史片段"));
        run->input.materials.append({excerpt.materialName(), bytes, true, run->input.endpoint, {}, {}});
    } else {
        for (const auto& turn : turns_) {
            if (turn.status == "completed") {
                run->previous.append({"user", turn.prompt, {}, {}});
                run->previous.append({"assistant", turn.text, {}, {}});
            }
        }
    }
    if (!withExcerpt && usesEndpoint(run->settings) && std::any_of(turns_.begin(), turns_.end(), [&](const HistoryTurn& turn) {
        return turn.status == "completed" && (!turn.materials.isEmpty() || turn.endpoint != settings_.endpoint);
    })) {
        const bool include = page_ && QMessageBox::question(page_, tr("本轮历史范围"),
            tr("将本会话以前已完成的问答文字一并发送到 %1？选择否将只发送本轮输入。").arg(settings_.endpoint),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
        if (!include) run->previous.clear();
        if (stopping_ || selected_ != before || !historyReady_ || runs_.contains(before) || admitting_.contains(before)) return reject();
    }
    admit(run, path, upload);
}

void SessionController::retry(const QString& taskId)
{
    if (!open_ || !historyReady_ || stopping_ || runs_.contains(selected_) || admitting_.contains(selected_)) return;
    auto existing = std::find_if(turns_.crbegin(), turns_.crend(), [&](const auto& t) { return t.taskId == taskId; });
    if (existing == turns_.crend() || existing->status == "completed") return;
    const auto original = *existing;
    if (original.mode == "agent" && (!agent_ || agentLifetime_.isCancellationRequested())) {
        showError(tr("重试此任务需要 Agent 和 Harness")); return;
    }
    if (original.provider != "replay" && original.provider != "vllm") { showError(tr("原模型尚未接入")); return; }
    const auto origin = selected_;
    auto run = std::make_shared<Run>();
    run->settings = {original.provider, original.model, original.endpoint, false};
    run->input = {origin, QUuid::createUuid().toString(QUuid::WithoutBraces), original.prompt, original.provider,
        original.model, original.endpoint, original.materials, original.mode};
    run->presetId = original.presetId;
    run->input.presetId = original.presetId;
    if (usesEndpoint(run->settings)) {
        QStringList files;
        for (const auto& m : original.materials) files << m.name;
        if (!page_ || QMessageBox::question(page_, tr("确认重试范围"),
                tr("重发原问题及已选快照到 %1？\n%2").arg(original.endpoint, files.join(", ")),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        if (stopping_ || selected_ != origin || !historyReady_ || runs_.contains(origin) || admitting_.contains(origin)) return;
    }
    admit(run, {}, false, taskId);
}

void SessionController::admit(std::shared_ptr<Run> run, const QString& path, bool upload, const QString& retryTask)
{
    const QString before = run->input.conversationId;
    admitting_.insert(before);
    lastError_.clear();
    render();
    lane_.post([this, run, before, path, upload, retryTask](HistoryLane::Storage& db) {
        if (!path.isEmpty()) run->input.materials.append(snapshot(path, !usesEndpoint(run->settings) || upload, run->input.endpoint));
        run->admission = retryTask.isEmpty() ? db->submit(run->input) : db->retry(retryTask, run->input.requestKey);
        auto history = db->turns(run->admission.conversationId);
        return [this, run, before, history] {
            admitting_.remove(before);
            if (stopping_ || cancelledAdmissions_.remove(before)) run->stop.requestCancel();
            if (page_) page_->acceptSend(before, run->input.requestKey);
            if (run->admission.replayed) {
                if (selected_ == before) load(run->admission.conversationId);
                return;
            }
            runs_.insert(run->admission.conversationId, run);
            if (selected_ == before) {
                load(run->admission.conversationId);
            }
            dispatch(run, history);
        };
    }, [this, before, token = run->input.requestKey](const QString& error) {
        admitting_.remove(before); cancelledAdmissions_.remove(before);
        if (page_) page_->rejectSend(before, token);
        showError(error); render();
    });
}

void SessionController::dispatch(std::shared_ptr<Run> run, QVector<HistoryTurn> history)
{
    ModelRequest baseline;
    baseline.messages = std::move(run->previous);
    baseline.config = {usesEndpoint(run->settings) ? ModelProvider::Vllm : ModelProvider::Replay,
        run->settings.model, QUrl(run->settings.endpoint)};
    baseline.approvedEndpoint = baseline.config.endpoint;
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
                if (run->presetId != "analysis") baseline.materialIds.append(m.materialId);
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
    model_->admit(id, baseline, materials, permitted, run->stop.token());
    if (run->stop.token().isCancellationRequested()) {
        run->pending = pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Cancelled"));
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

void SessionController::update(const std::shared_ptr<Run>& run, const ports::PublicUpdate& event)
{
    if (event.kind.startsWith("decision_") || event.id.startsWith("llm.decision/")) return;
    auto canonical = event;
    if (event.kind == "approval_requested") {
        canonical.text = run->approvalScopes.value(event.id);
        if (canonical.text.isEmpty()) canonical.text = model_->materialApprovalLabel(run->admission.runId, event.id);
        if (canonical.text.isEmpty()) {
            run->stop.requestCancel();
            showError(tr("无法核实本次读取的资料范围"));
            return;
        }
        run->approvalScopes.insert(event.id, canonical.text);
    }
    lane_.post([this, run, event = std::move(canonical)](HistoryLane::Storage& db) {
        const bool inserted = db->appendPublicEvent(run->admission.runId, event.id, event.kind, event.text);
        return [this, run, event, inserted] {
            if (!inserted || runs_.value(run->admission.conversationId) != run) return;
            if (event.kind == "approval_requested" && !run->settling && !run->stop.token().isCancellationRequested())
                run->approval = {event.id, tr("允许本次操作？"), event.text};
            if (selected_ == run->admission.conversationId) load(selected_);
        };
    }, [this, run](const QString& error) { run->stop.requestCancel(); showError(error); });
}

void SessionController::decide(const QString& action, bool allow)
{
    const auto run = runs_.value(selected_);
    if (!run || !agent_ || agentLifetime_.isCancellationRequested() || run->approval.id != action) return;
    const auto scope = run->approval.detail;
    run->approval = {};
    render();
    lane_.post([this, run, action, allow, scope](HistoryLane::Storage& db) {
        const auto id = run->admission.runId;
        const auto kind = allow ? QStringLiteral("decision_allowed") : QStringLiteral("decision_denied");
        const bool inserted = db->appendPublicEvent(id, "llm.decision/" + action, kind, scope);
        return [this, run, action, allow, id, inserted] {
            if (!inserted || run->settling || run->stop.token().isCancellationRequested() ||
                !agent_ || agentLifetime_.isCancellationRequested()) return;
            if (!model_->approveMaterial(id, action, allow) && allow) {
                run->stop.requestCancel();
                showError(tr("该资料读取许可已失效"));
                return;
            }
            bool accepted = false;
            const auto result = agent_->withService([&](ports::AgentPort& port) {
                accepted = port.answer(id, action, allow);
            });
            if (!result.hasValue() || !accepted) {
                model_->approveMaterial(id, action, false);
                run->stop.requestCancel();
                showError(tr("此审批已失效"));
            }
            if (selected_ == run->admission.conversationId) load(selected_);
        };
    }, [this, run](const QString& reason) { run->stop.requestCancel(); showError(reason); });
}

void SessionController::cancelSelected()
{
    if (admitting_.contains(selected_)) cancelledAdmissions_.insert(selected_);
    auto run = runs_.value(selected_);
    if (!run || run->settling) return;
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
    agent_.reset();
    for (const auto& run : runs_) if (run->input.mode == "agent") run->stop.requestCancel();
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
    }
    const auto usage = model_->usage(run->admission.runId);
    model_->release(run->admission.runId);
    lane_.post([this, run, outcome, text, usage](HistoryLane::Storage& db) {
        const auto references = outcome == HistoryOutcome::Completed ? run->answer->references : QStringList{};
        if (!db->finish(run->admission.runId, run->admission.attemptId, outcome, text, references, usage))
            throw std::runtime_error("The public history rejected the run settlement.");
        return [this, run] {
            runs_.remove(run->admission.conversationId);
            load(selected_);
        };
    }, [this, run](const QString& error) {
        runs_.remove(run->admission.conversationId);
        for (const auto& active : runs_) active->stop.requestCancel();
        open_ = false; showError(error); render();
    });
}

void SessionController::poll()
{
    if (!stopping_ && lifetime_.isCancellationRequested()) stop();
    if (agent_ && agentLifetime_.isCancellationRequested()) detachAgent();
    for (const auto& run : runs_.values())
        if (!run->settling && run->pending && run->pending->isReady()) finish(run);
    if (stopping_ && !closingLane_ && runs_.isEmpty() && admitting_.isEmpty()) {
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
    stopping_ = true;
    for (const auto& run : runs_) run->stop.requestCancel();
    timer_.start();
    return stopped_.task();
}
}
