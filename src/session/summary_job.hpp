#pragma once
#include "context_summary.hpp"
#include <plugin_runtime/cancellation.hpp>
#include <future>
#include <optional>

namespace loom_ai {

// The session owner polls one in-flight request. Closing a page or changing
// the selected scope cancels its work before the plugin can unload.
class SummaryJob final {
public:
    using Generate = std::function<ModelResult(const ContextSummaryRequest&, const Cancelled&)>;
    explicit SummaryJob(Generate generate = summarizeLocalContext);
    ~SummaryJob();
    bool busy() const { return future_.valid(); }
    void start(ContextSummaryRequest request);
    void cancel();
    std::optional<ModelResult> takeFinished();

private:
    Generate generate_;
    plugin_runtime::CancellationSource cancellation_;
    std::future<ModelResult> future_;
};
}
