#include "model_dispatch.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <iostream>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    using namespace loom_ai;
    const QUrl endpoint(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()));
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
    if (!isLocalModelEndpoint(endpoint) || model.trimmed().isEmpty()) return 1;
    ModelRequest request;
    request.config = {ModelProvider::Vllm, model, endpoint};
    request.approvedEndpoint = endpoint;
    request.messages = {{"user", "List a short three-step plan to sort a box of postcards by city using labeled envelopes."}};
    ModelDispatch gateway;
    plugin_runtime::CancellationSource stop;
    gateway.admit("postcard-plan", request, {}, {}, stop.token(), "plan");
    auto output = std::make_shared<ports::PlanReply>();
    auto task = gateway.plan("postcard-plan", stop.token(), output);
    QElapsedTimer elapsed;
    elapsed.start();
    while (!task.isReady() && elapsed.elapsed() < 160000) {
        if (elapsed.elapsed() > 145000) stop.requestCancel();
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    auto result = task.tryResult();
    if (!result || !result->hasValue()) {
        std::cerr << (result ? result->error().message : "Plan timed out") << '\n';
        return 1;
    }
    if (!ports::validPlan(*output)) return 1;
    std::cout << model.toStdString() << " returned " << output->steps.size() << " proposed steps\n";
    for (const auto& step : output->steps) std::cout << step.text.toStdString() << '\n';
    return 0;
}
