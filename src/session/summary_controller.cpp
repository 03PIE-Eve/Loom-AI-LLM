#include "summary_controller.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace loom_ai {
SummaryController::SummaryController(HistoryLane& lane, std::function<void(const QString&)> beginWrite, std::function<void(const QString&)> reload,
                                     std::function<void(const QString&)> error)
    : lane_(lane), beginWrite_(std::move(beginWrite)), reload_(std::move(reload)), error_(std::move(error)) {}

void SummaryController::bind(View* page)
{
    closeDialog();
    if (page_) disconnect(page_, nullptr, this, nullptr);
    page_ = page;
    connect(page, &View::contextSummaryOpenRequested, this, &SummaryController::open);
    connect(page, &View::contextSummaryGenerateRequested, this, &SummaryController::generate);
    connect(page, &View::contextSummaryApplyRequested, this, &SummaryController::apply);
    connect(page, &View::fullHistoryRequested, this, &SummaryController::restore);
    connect(page, &View::contextSummaryCancelRequested, this, [this](const QString& id) {
        if (dialog_ == id) closeDialog();
    });
    connect(page, &QObject::destroyed, this, [this] { page_.clear(); closeDialog(); });
    refresh();
}

void SummaryController::setHistory(QString conversation, const QVector<HistoryTurn>& history,
                                   std::optional<HistorySummary> stored)
{
    if (conversation_ != conversation) closeDialog();
    conversation_ = std::move(conversation);
    turns_.clear();
    for (const auto& t : history)
        if (t.status == "completed" && t.mode != "goal") turns_.append({t.runId, t.prompt, t.text});
    stored_ = std::move(stored);
    storedPrefix_ = coveredCount();
    refresh();
}

int SummaryController::coveredCount() const
{
    if (!stored_ || stored_->conversationId != conversation_) return 0;
    const auto end = std::find_if(turns_.cbegin(), turns_.cend(), [&](const auto& t) { return t.runId == stored_->endRunId; });
    if (end == turns_.cend()) return 0;
    const int count = int(end - turns_.cbegin()) + 1;
    return contextSummaryDigest(conversation_, turns_.mid(0, count)) == stored_->digest ? count : 0;
}

void SummaryController::setRoute(const Settings& settings, bool ready)
{
    if (settings_.provider != settings.provider || settings_.model != settings.model || settings_.endpoint != settings.endpoint)
        closeDialog();
    settings_ = settings;
    ready_ = ready;
    refresh();
}

void SummaryController::refresh()
{
    if (!page_) return;
    const bool usable = ready_ && !job_.busy() && !turns_.isEmpty() && settings_.provider == "vllm" &&
                        !settings_.model.isEmpty() && isLocalModelEndpoint(QUrl(settings_.endpoint));
    page_->setContextSummaryState(usable, stored_.has_value(), usesStoredSummary());
}

void SummaryController::open(const QString& conversation)
{
    if (!ready_ || !page_ || conversation.isEmpty() || conversation != conversation_ || turns_.isEmpty() || job_.busy() ||
        (!stored_ && (settings_.provider != "vllm" || !isLocalModelEndpoint(QUrl(settings_.endpoint))))) return;
    closeDialog();
    dialog_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    shown_ = turns_;
    page_->openContextSummary(dialog_, conversation_, shown_, QUrl(settings_.endpoint), settings_.model,
                              stored_ ? stored_->text : QString{});
}

void SummaryController::generate(const QString& dialog, const QString& lastRun)
{
    if (dialog.isEmpty() || dialog != dialog_ || !page_ || job_.busy()) return;
    const auto end = std::find_if(shown_.cbegin(), shown_.cend(), [&](const auto& t) { return t.runId == lastRun; });
    if (!ready_ || end == shown_.cend() || settings_.provider != "vllm" || !isLocalModelEndpoint(QUrl(settings_.endpoint))) {
        closeDialog();
        return;
    }
    const int count = int(end - shown_.cbegin()) + 1;
    approved_ = {conversation_, shown_.mid(0, count), {ModelProvider::Vllm, settings_.model, QUrl(settings_.endpoint)}, {}};
    approved_.consent = contextSummaryScope(approved_);
    if (approved_.consent->digest != contextSummaryDigest(conversation_, turns_.mid(0, count))) {
        closeDialog();
        error_(tr("选中的问答已变化，请重新选择摘要范围"));
        return;
    }
    preview_.clear();
    jobDialog_ = dialog_;
    try { job_.start(approved_); }
    catch (const std::exception& e) { page_->setContextSummaryResult(dialog_, {}, QString::fromUtf8(e.what())); }
    refresh();
}

void SummaryController::poll()
{
    auto result = job_.takeFinished();
    if (!result) return;
    if (page_ && !dialog_.isEmpty() && dialog_ == jobDialog_) {
        if (result->status == ModelStatus::Completed) preview_ = result->text;
        page_->setContextSummaryResult(dialog_, preview_, result->error);
    }
    jobDialog_.clear();
    refresh();
}

void SummaryController::apply(const QString& dialog)
{
    if (!ready_ || dialog.isEmpty() || dialog != dialog_ || preview_.isEmpty() || !approved_.consent) return;
    const HistorySummary record{conversation_, approved_.turns.last().runId, preview_, settings_.endpoint,
                                settings_.model, approved_.consent->digest};
    closeDialog();
    beginWrite_(record.conversationId);
    lane_.post([this, record](HistoryLane::Storage& db) {
        db->applySummary(record);
        return [this, id = record.conversationId] { reload_(id); };
    }, [this, id = record.conversationId](const QString& reason) { error_(reason); reload_(id); });
}

void SummaryController::restore(const QString& conversation)
{
    if (conversation.isEmpty() || conversation != conversation_ || !stored_) return;
    closeDialog();
    beginWrite_(conversation);
    lane_.post([this, conversation](HistoryLane::Storage& db) {
        db->restoreFullHistory(conversation);
        return [this, conversation] { reload_(conversation); };
    }, [this, conversation](const QString& reason) { error_(reason); reload_(conversation); });
}

void SummaryController::closeDialog()
{
    const auto old = std::exchange(dialog_, QString{});
    job_.cancel();
    shown_.clear();
    approved_ = {};
    preview_.clear();
    if (page_ && !old.isEmpty()) page_->closeContextSummary(old);
}

bool SummaryController::usesStoredSummary() const
{
    return storedPrefix_ > 0 && settings_.provider == "vllm" &&
           stored_->endpoint == settings_.endpoint && stored_->model == settings_.model;
}

QVector<ModelMessage> SummaryController::messagesForRun() const
{
    QVector<ModelMessage> result;
    int begin = 0;
    if (usesStoredSummary()) {
        const auto quoted = QJsonDocument(QJsonObject{{"conversation_summary", stored_->text}}).toJson(QJsonDocument::Compact);
        result.append({"user", tr("以下是先前问答的摘要，供本轮参考。\n") + QString::fromUtf8(quoted)});
        begin = storedPrefix_;
    }
    for (int i = begin; i < turns_.size(); ++i) {
        result.append({"user", turns_[i].prompt});
        result.append({"assistant", turns_[i].answer});
    }
    return result;
}
}
