#include "model_gateway.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <iostream>

using namespace loom_ai;

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QUrl local(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", "http://127.0.0.1:8000/v1/chat/completions"));
    const QString model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    if (!isLocalModelEndpoint(local) || model.trimmed().isEmpty()) {
        std::cerr << "The live test requires a loopback chat endpoint and a model ID.\n";
        return 1;
    }
    ModelRequest request;
    request.config = {ModelProvider::Vllm, model, local};
    request.approvedEndpoint = local;
    request.messages = {{"user", "Copy the eight-digit Sample-ID from the synthetic test record. Output only those eight digits."}};
    // The challenge occurs only in the attachment; an echo of the prompt cannot pass.
    const auto challenge = QString::number(10000000 + QRandomGenerator::global()->bounded(90000000));
    request.materials = {{"test-record.md", QStringLiteral("Sample-ID: ") + challenge, false}};
    int chunks = 0;
    auto count = [&](const QString&) { ++chunks; };
    const auto denied = runModel(request, {}, count);
    if (denied.status != ModelStatus::Failed || chunks || !denied.error.contains("approved")) {
        std::cerr << "Missing material approval was not rejected: " << denied.error.toStdString() << '\n';
        return 1;
    }
    // An intentionally non-routable name verifies the allowlist before credential lookup or WinHTTP.
    // Only real wire dispatch below is to the validated loopback address.
    const QUrl forbidden("https://model.invalid/v1/chat/completions");
    if (isLocalModelEndpoint(forbidden)) return 1;
    request.config.endpoint = forbidden;
    request.approvedEndpoint = forbidden;
    request.materials.first().allowModelSend = true;
    const auto disallowed = runModel(request, {}, count);
    if (disallowed.status != ModelStatus::Failed || chunks || !disallowed.error.contains("endpoint")) {
        std::cerr << "External endpoint was not rejected: " << disallowed.error.toStdString() << '\n';
        return 1;
    }

    request.config.endpoint = local;
    request.approvedEndpoint = local;
    QString streamed;
    QElapsedTimer elapsed;
    elapsed.start();
    const auto result = runModel(request, [&] { return elapsed.elapsed() > 150000; }, [&](const QString& piece) {
        if (!piece.isEmpty()) { ++chunks; streamed += piece; }
    });
    if (result.status != ModelStatus::Completed || chunks < 1 || result.text != streamed ||
        !streamed.contains(challenge) || !result.toolCalls.isEmpty()) {
        std::cerr << "Local wire validation failed: " << result.error.toStdString() << " chunks=" << chunks
                  << " answer=" << streamed.toStdString() << " expected=" << challenge.toStdString() << '\n';
        return 1;
    }
    std::cout << model.toStdString() << " returned the synthetic material ID. Deltas=" << chunks
              << " elapsed_ms=" << elapsed.elapsed() << " usage_reported=" << result.usage.has_value() << '\n';
    return 0;
}
