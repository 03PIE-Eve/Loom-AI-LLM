#include "context_summary.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <iostream>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    using namespace loom_ai;
    ContextSummaryRequest request;
    request.conversationId = "synthetic-summary";
    request.config = {ModelProvider::Vllm, qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"),
        QUrl(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()))};
    const auto code = QString::number(10000000 + QRandomGenerator::global()->bounded(90000000));
    request.turns = {{"synthetic-1", "Our team sorted the postcards from two training boxes. Which label will the next volunteer need?",
        "The handoff label is " + code + ". This number identifies the sorted training boxes and is essential for the next volunteer."},
        {"synthetic-2", "What is still open, and should we preserve the exact label when we summarize this training handoff?",
         "The open task is to count the postcards in box B before Friday. Preserve the handoff label " + code +
         " exactly. The volunteers have already sorted the cards by city and removed duplicate envelopes."}};
    request.consent = contextSummaryScope(request);
    QElapsedTimer elapsed;
    elapsed.start();
    const auto result = summarizeLocalContext(request, [&] { return elapsed.elapsed() > 145000; });
    if (result.status != ModelStatus::Completed || !result.text.contains(code)) {
        std::cerr << "Synthetic summary validation failed: " << result.error.toStdString() << '\n';
        return 1;
    }
    std::cout << request.config.model.toStdString() << " preserved the synthetic handoff label, summary_bytes="
              << result.text.toUtf8().size() << " elapsed_ms=" << elapsed.elapsed() << '\n';
    return 0;
}
