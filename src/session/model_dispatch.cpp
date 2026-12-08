#include "model_dispatch.hpp"
#include <QCryptographicHash>
#include <QHash>
#include <QJsonDocument>
#include <QTextCodec>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <mutex>
#include <optional>
#include <thread>

namespace loom_ai {
namespace {
namespace pr = plugin_runtime;
using namespace ports;

struct Call {
    pr::Promise<void> done;
    pr::CancellationSource stop;
    pr::CancellationToken ownerStop, stepStop;
    std::mutex mutex;
    QString chunks;
    std::atomic<bool> finished{false};
    ModelResult result{ModelStatus::Failed, {}, {}, {}};
    std::thread worker;
    Delta delta;
    std::shared_ptr<ModelReply> output;
    QJsonArray submitted;
    QStringList references;
    bool cancelled() const {
        return stop.token().isCancellationRequested() || ownerStop.isCancellationRequested() || stepStop.isCancellationRequested();
    }
};

struct Admission {
    ModelRequest baseline;
    QHash<QString, Material> materials;
    QSet<QString> permitted;
    pr::CancellationToken stop;
    bool released = false;
    bool completedStep = false;
    ModelUsage usage;
    QJsonArray verifiedPrefix, issuedTools;
    QStringList verifiedReferences;
    std::shared_ptr<Call> call;
};

QString snapshotBody(const Material& mat, QString& text)
{
    if (QCryptographicHash::hash(mat.bytes, QCryptographicHash::Sha256).toHex() != mat.sha256)
        return QStringLiteral("Snapshot digest does not match.");
    QTextCodec::ConverterState decoder;
    text = QTextCodec::codecForName("UTF-8")->toUnicode(mat.bytes.constData(), mat.bytes.size(), &decoder);
    if (decoder.invalidChars || decoder.remainingChars || text.contains(QChar::Null))
        return QStringLiteral("Snapshot is not UTF-8 text.");
    return {};
}

QString continuation(const Admission& a, const ModelStep& step, ModelRequest& request)
{
    const auto size = a.verifiedPrefix.size();
    if ((a.completedStep && a.issuedTools.isEmpty()) || step.continuation.size() != size + a.issuedTools.size())
        return QStringLiteral("Unexpected model continuation.");
    for (int i = 0; i < size; ++i)
        if (step.continuation.at(i) != a.verifiedPrefix.at(i)) return QStringLiteral("Prior model history changed.");

    QSet<QString> refs(a.verifiedReferences.cbegin(), a.verifiedReferences.cend());
    for (int i = 0; i < a.issuedTools.size(); ++i) {
        const auto call = a.issuedTools.at(i).toObject();
        const auto fn = call.value("function").toObject();
        const auto args = QJsonDocument::fromJson(fn.value("arguments").toString().toUtf8()).object();
        const QString id = args.value("materialId").toString();
        const auto msg = step.continuation.at(size + i).toObject();
        if (msg.size() != 3 || msg.value("role") != "tool" || msg.value("tool_call_id") != call.value("id") ||
            !msg.value("content").isString() || fn.value("name") != "read_material" || !a.materials.contains(id) ||
            !request.materialIds.contains(id) || args.size() != 1)
            return QStringLiteral("Tool result does not match an admitted material call.");
        if (request.config.provider == ModelProvider::Vllm && !a.permitted.contains(id))
            return QStringLiteral("The selected endpoint cannot receive this material.");
        QString expected;
        const auto error = snapshotBody(a.materials.value(id), expected);
        if (!error.isEmpty()) return error;
        if (msg.value("content").toString() != expected)
            return QStringLiteral("Tool output does not match the accepted snapshot.");
        refs.insert(id);
    }
    if (refs != QSet<QString>(step.referencedMaterials.cbegin(), step.referencedMaterials.cend()))
        return QStringLiteral("Tool result references do not match.");
    for (const auto& value : step.continuation) {
        const auto obj = value.toObject();
        request.messages.append({obj.value("role").toString(), obj.value("content").toString(),
                                 obj.value("tool_call_id").toString(), obj.value("tool_calls").toArray()});
    }
    return {};
}

QString makeRequest(const Admission& a, const ModelStep& step, ModelRequest& request)
{
    request = a.baseline;
    for (const auto& tool : step.tools) {
        if (tool.name.isEmpty() || tool.generation.isEmpty() || tool.function.value("name").toString() != tool.name)
            return QStringLiteral("Invalid published tool description.");
        request.tools.append(QJsonObject{{"type", "function"}, {"function", tool.function}});
    }
    return continuation(a, step, request);
}
}

struct ModelDispatch::State {
    ModelDispatch::Runner runner;
    QHash<QString, std::shared_ptr<Admission>> runs;
    QTimer timer;
    bool closing = false;
    pr::Promise<void> drained;

    void tick()
    {
        // A UI callback may release a Run or admit a separate conversation.
        const auto keys = runs.keys();
        for (const auto& key : keys) {
            auto a = runs.value(key);
            auto call = a ? a->call : nullptr;
            if (!call) continue;
            // Observe completion before extracting chunks: a finished worker cannot enqueue any more.
            const bool finished = call->finished.load(std::memory_order_acquire);
            QString deltas;
            { std::lock_guard<std::mutex> guard(call->mutex); deltas.swap(call->chunks); }
            if (!deltas.isEmpty() && !call->cancelled() && call->delta) {
                try { call->delta(deltas); }
                catch (...) { call->stop.requestCancel(); }
            }
            if (!finished || a->call != call) continue;
            call->worker.join();
            a->call.reset();
            if (a->released) runs.remove(key);
            const auto& result = call->result;
            if (call->cancelled() || result.status == ModelStatus::Cancelled) {
                call->done.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "Model request cancelled"));
            } else if (result.status == ModelStatus::Failed) {
                call->done.reject(pr::makeError(pr::ErrorCode::CallbackFailed, result.error.toStdString()));
            } else {
                ++a->usage.completedCalls;
                if (result.usage) {
                    ++a->usage.reportedCalls;
                    a->usage.inputTokens += result.usage->inputTokens;
                    a->usage.outputTokens += result.usage->outputTokens;
                    a->usage.totalTokens += result.usage->totalTokens;
                }
                *call->output = {result.text, result.toolCalls};
                a->completedStep = true;
                a->verifiedPrefix = call->submitted;
                a->issuedTools = result.toolCalls;
                a->verifiedReferences = call->references;
                if (!result.toolCalls.isEmpty()) {
                    a->verifiedPrefix.append(QJsonObject{{"role", "assistant"}, {"content", result.text},
                                                         {"tool_calls", result.toolCalls}});
                }
                call->done.resolve();
            }
        }
        bool busy = false;
        for (const auto& a : runs) if (a->call) { busy = true; break; }
        if (!busy) {
            timer.stop();
            if (closing) drained.resolve();
        }
    }

    void close()
    {
        closing = true;
        const auto keys = runs.keys();
        for (const auto& id : keys) {
            auto a = runs.value(id);
            a->released = true;
            if (a->call) a->call->stop.requestCancel();
            else runs.remove(id);
        }
        if (runs.isEmpty()) drained.resolve();
    }
};

ModelDispatch::ModelDispatch(QObject* parent) : ModelDispatch(runModel, parent) {}

ModelDispatch::ModelDispatch(Runner runner, QObject* parent) : QObject(parent), state_(std::make_shared<State>())
{
    state_->runner = std::move(runner);
    state_->timer.setInterval(12);
    QObject::connect(&state_->timer, &QTimer::timeout, this, [weak = std::weak_ptr<State>(state_)] {
        if (auto state = weak.lock()) state->tick();
    });
}

ModelDispatch::~ModelDispatch()
{
    state_->close();
    // Emergency synchronous teardown when the owner is destroyed before its shutdown task settles.
    for (const auto& a : state_->runs) {
        auto call = a->call;
        if (!call) continue;
        if (call->worker.joinable()) call->worker.join();
        a->call.reset();
        call->done.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "Model dispatch destroyed"));
    }
    state_->drained.resolve();
}

void ModelDispatch::admit(const QString& id, ModelRequest baseline, QVector<ports::Material> materials,
                          QSet<QString> permitted, pr::CancellationToken stop)
{
    if (state_->closing || id.isEmpty() || state_->runs.contains(id)) return;
    auto a = std::make_shared<Admission>();
    a->baseline = std::move(baseline);
    a->permitted = std::move(permitted);
    a->stop = std::move(stop);
    for (const auto& material : materials) {
        if (material.id.isEmpty() || a->materials.contains(material.id)) return;
        a->materials.insert(material.id, material);
    }
    state_->runs.insert(id, std::move(a));
}

ModelUsage ModelDispatch::usage(const QString& id) const
{
    const auto a = state_->runs.value(id);
    return a ? a->usage : ModelUsage{};
}

void ModelDispatch::release(const QString& id)
{
    const auto a = state_->runs.value(id);
    if (!a) return;
    a->released = true;
    if (a->call) a->call->stop.requestCancel();
    else state_->runs.remove(id);
}

ports::Task ModelDispatch::generate(ports::ModelStep step, ports::Delta delta, std::shared_ptr<ports::ModelReply> output)
{
    if (thread() != QThread::currentThread())
        return pr::failedTask(pr::makeError(pr::ErrorCode::WrongThread, "Model call requires the owning thread"));
    auto a = state_->runs.value(step.runId);
    if (!a || a->released || state_->closing || !output)
        return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Model Run is not admitted"));
    if (a->stop.isCancellationRequested() || step.cancel.isCancellationRequested())
        return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Model request cancelled"));
    if (a->call) return pr::failedTask(pr::makeError(pr::ErrorCode::ConfigConflict, "Model Run is busy"));
    ModelRequest request;
    const auto error = makeRequest(*a, step, request);
    if (!error.isEmpty()) return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, error.toStdString()));
    auto call = std::make_shared<Call>();
    call->ownerStop = a->stop;
    call->stepStop = step.cancel;
    call->output = std::move(output);
    call->delta = std::move(delta);
    call->submitted = std::move(step.continuation);
    call->references = std::move(step.referencedMaterials);
    try {
        call->worker = std::thread([call, request = std::move(request), runner = state_->runner] {
            try {
                call->result = runner(request, [call] { return call->cancelled(); }, [call](const QString& chunk) {
                    std::lock_guard<std::mutex> guard(call->mutex);
                    call->chunks += chunk;
                });
            } catch (...) {
                call->result = {ModelStatus::Failed, QStringLiteral("Model worker failed."), {}, {}};
            }
            call->finished.store(true, std::memory_order_release);
        });
    } catch (const std::system_error&) {
        return pr::failedTask(pr::makeError(pr::ErrorCode::ActivationFailed, "Could not start model worker"));
    }
    a->call = call;
    if (!state_->timer.isActive()) state_->timer.start();
    return call->done.task();
}

ports::Task ModelDispatch::shutdown()
{
    state_->close();
    return state_->drained.task();
}
} // namespace loom_ai
