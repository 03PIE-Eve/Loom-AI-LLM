#include "summary_job.hpp"
#include <QObject>
#include <chrono>
#include <stdexcept>

namespace loom_ai {
SummaryJob::SummaryJob(Generate generate) : generate_(std::move(generate)) {}

SummaryJob::~SummaryJob()
{
    cancel();
    if (future_.valid()) future_.wait();
}

void SummaryJob::start(ContextSummaryRequest request)
{
    if (busy()) throw std::logic_error("A context summary is already in flight");
    cancellation_ = plugin_runtime::CancellationSource{};
    future_ = std::async(std::launch::async,
        [request = std::move(request), generate = generate_, token = cancellation_.token()] {
            return generate(request, [&] { return token.isCancellationRequested(); });
        });
}

void SummaryJob::cancel()
{
    if (busy()) cancellation_.requestCancel();
}

std::optional<ModelResult> SummaryJob::takeFinished()
{
    if (!busy() || future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
    try { return future_.get(); }
    catch (const std::exception& e) { return ModelResult{ModelStatus::Failed, QString::fromUtf8(e.what()), {}, {}}; }
    catch (...) { return ModelResult{ModelStatus::Failed, QObject::tr("本机模型生成摘要失败"), {}, {}}; }
}
}
