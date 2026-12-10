#include "session_controller.hpp"

namespace loom_ai {
namespace pr = plugin_runtime;

void SessionController::requestConversationTitle(const HistoryAdmission& admission, const QString& model, const QString& endpoint)
{
    if (stopping_ || !open_ || lifetime_.isCancellationRequested()) return;
    const auto job = titleJobs_.constFind(admission.conversationId);
    if (job == titleJobs_.cend() || job->stop.token().isCancellationRequested())
        return storeConversationTitle(admission, model, endpoint, {});
    const auto stop = job->stop.token();
    lane_.post([this, admission, model, endpoint, stop](HistoryLane::Storage& db) {
        const auto prompt = db && !stop.isCancellationRequested() ? db->firstTurnTitlePrompt(admission, model, endpoint) : std::nullopt;
        return [this, admission, model, endpoint, stop, prompt] {
            if (stopping_ || !open_ || lifetime_.isCancellationRequested()) return;
            if (!prompt || stop.isCancellationRequested()) return storeConversationTitle(admission, model, endpoint, {});

            auto output = std::make_shared<ports::ModelReply>();
            const ModelConfig route{ModelProvider::Vllm, model, QUrl(endpoint)};
            model_->generateConversationTitle(route, *prompt, stop, output).thenOn(scheduler_,
                [this, admission, model, endpoint, stop, output](const pr::Result<void>& result) {
                    if (stopping_ || !open_ || lifetime_.isCancellationRequested()) return;
                    const auto title = result.hasValue() ? decodeConversationTitle(output->text) : std::nullopt;
                    storeConversationTitle(admission, model, endpoint, title.value_or(QString{}), stop);
                });
        };
    }, [this, id = admission.conversationId](const QString&) { titleJobs_.remove(id); });
}

void SessionController::storeConversationTitle(const HistoryAdmission& admission, const QString& model, const QString& endpoint,
                                               QString title, pr::CancellationToken stop)
{
    lane_.post([this, admission, model, endpoint, title = std::move(title), stop, filter = filter_, generation = refresh_](HistoryLane::Storage& db) {
        const bool changed = db && db->applyFirstTurnTitle(admission, model, endpoint, title, [&stop] { return stop.isCancellationRequested(); });
        auto conversation = changed ? db->conversation(admission.conversationId) : std::nullopt;
        auto sessions = changed ? db->searchConversations(filter.title, filter.archived, filter.workspace) : QVector<HistoryConversation>{};
        return [this, id = admission.conversationId, generation, conversation = std::move(conversation), sessions = std::move(sessions)]() mutable {
            titleJobs_.remove(id);
            if (!conversation || stopping_ || !open_ || generation != refresh_) return;
            conversations_ = std::move(sessions);
            if (selected_ == id) selectedTitle_ = conversation->title;
            render();
        };
    }, [this, id = admission.conversationId](const QString&) { titleJobs_.remove(id); });
}
}
