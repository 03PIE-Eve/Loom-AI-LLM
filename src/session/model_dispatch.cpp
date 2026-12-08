#include "model_dispatch.hpp"
#include <QCryptographicHash>
#include <QHash>
#include <QJsonDocument>
#include <QTextCodec>
#include <QThread>
#include <QTimer>
#include <QUuid>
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
    std::shared_ptr<PlanReply> plan;
    QJsonArray submitted;
    QSet<QString> offered;
    QStringList references;
    bool cancelled() const {
        return stop.token().isCancellationRequested() || ownerStop.isCancellationRequested() || stepStop.isCancellationRequested();
    }
};

bool validReturnedTools(const Call& call)
{
    QSet<QString> ids;
    for (const auto& entry : call.result.toolCalls) {
        const auto object = entry.toObject();
        const auto id = object.value("id").toString();
        const auto name = object.value("function").toObject().value("name").toString();
        if (id.isEmpty() || ids.contains(id) || !call.offered.contains(name)) return false;
        ids.insert(id);
    }
    return true;
}

struct PreparedRead {
    QString materialId, callId, ticket;
    bool approved = false;
};

struct Admission {
    ModelRequest baseline;
    bool planning = false;
    QHash<QString, Material> materials;
    QSet<QString> permitted;
    pr::CancellationToken stop;
    bool released = false;
    bool completedStep = false;
    ModelUsage usage;
    QJsonArray verifiedPrefix, issuedTools;
    QHash<QString, PreparedRead> reads;
    QSet<QString> usedActions, reservedCalls, checkedCalls;
    QStringList verifiedReferences;
    std::shared_ptr<Call> call;
};

bool decodePlan(const QString& text, PlanReply& output)
{
    if (text.size() > 16384) return false;
    const auto object = QJsonDocument::fromJson(text.toUtf8()).object();
    if (object.size() != 1 || !object.value("steps").isArray()) return false;
    PlanReply result;
    for (const auto& entry : object.value("steps").toArray()) {
        const auto item = entry.toObject();
        if (item.size() != 1 || !item.value("text").isString()) return false;
        result.steps.append({item.value("text").toString()});
    }
    if (!validPlan(result)) return false;
    output = std::move(result);
    return true;
}

QString planningRequest(const Admission& a, ModelRequest& request)
{
    request = a.baseline;
    if (a.completedStep || !a.materials.isEmpty() || !request.materials.isEmpty() || !request.materialIds.isEmpty() ||
        !request.tools.isEmpty() || request.messages.isEmpty() || request.messages.last().role != "user")
        return QStringLiteral("A plan requires a new messages-only Run.");
    for (const auto& message : request.messages)
        if ((message.role != "assistant" && message.role != "user") || !message.toolCalls.isEmpty() || !message.toolCallId.isEmpty())
            return QStringLiteral("A plan accepts conversational messages only.");
    request.output = ModelOutput::Plan;
    request.messages.prepend({"system", QStringLiteral(
        "Propose a concrete ordered plan for the last user's request in their language. Return only a JSON object "
        "with exactly one key: steps. Its value is a list of 1 to 12 items, each exactly {\"text\":\"a single action\"}. "
        "Each text must be distinct, on one line, at most 240 characters. Describe proposed work; do not claim it was done.")});
    return {};
}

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
            !request.materialIds.contains(id) || args.size() != 1 ||
            !a.checkedCalls.contains(call.value("id").toString()))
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
            } else if (!validReturnedTools(*call)) {
                call->done.reject(pr::makeError(pr::ErrorCode::AbiProtocol, "Model returned an ambiguous or unavailable tool call"));
            } else if (call->plan && !decodePlan(result.text, *call->plan)) {
                call->done.reject(pr::makeError(pr::ErrorCode::AbiProtocol, "Model returned an invalid plan"));
            } else {
                ++a->usage.completedCalls;
                if (result.usage) {
                    ++a->usage.reportedCalls;
                    a->usage.inputTokens += result.usage->inputTokens;
                    a->usage.outputTokens += result.usage->outputTokens;
                    a->usage.totalTokens += result.usage->totalTokens;
                }
                if (call->output) *call->output = {result.text, result.toolCalls};
                a->completedStep = true;
                a->verifiedPrefix = call->submitted;
                a->issuedTools = result.toolCalls;
                a->reads.clear();
                a->reservedCalls.clear();
                a->checkedCalls.clear();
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
                          QSet<QString> permitted, pr::CancellationToken stop, QString presetId)
{
    if (state_->closing || id.isEmpty() || state_->runs.contains(id)) return;
    auto a = std::make_shared<Admission>();
    a->baseline = std::move(baseline);
    a->planning = presetId == QStringLiteral("plan");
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

pr::Result<QString> ModelDispatch::prepare(const QString& run, const QString& action, const Material& metadata)
{
    using Result = pr::Result<QString>;
    if (thread() != QThread::currentThread())
        return Result::failure(pr::makeError(pr::ErrorCode::WrongThread, "Read preparation requires the owning thread"));
    const auto a = state_->runs.value(run);
    if (!a || a->released || a->stop.isCancellationRequested() || a->call || action.isEmpty() ||
        a->usedActions.contains(action) || !metadata.bytes.isEmpty() || !a->baseline.materialIds.contains(metadata.id))
        return Result::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "Material action is outside this Run"));
    const auto material = a->materials.constFind(metadata.id);
    if (material == a->materials.cend() || material->name != metadata.name || material->sha256 != metadata.sha256 ||
        QCryptographicHash::hash(material->bytes, QCryptographicHash::Sha256).toHex() != metadata.sha256)
        return Result::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "Unknown material snapshot"));
    for (const auto& value : a->issuedTools) {
        const auto call = value.toObject();
        const auto callId = call.value("id").toString();
        const auto fn = call.value("function").toObject();
        const auto args = QJsonDocument::fromJson(fn.value("arguments").toString().toUtf8()).object();
        if (fn.value("name") != "read_material" || args.size() != 1 || args.value("materialId") != metadata.id ||
            callId.isEmpty() || a->reservedCalls.contains(callId)) continue;
        const auto ticket = QUuid::createUuid().toString(QUuid::WithoutBraces);
        a->usedActions.insert(action);
        a->reservedCalls.insert(callId);
        a->reads.insert(action, {metadata.id, callId, ticket, false});
        return Result::success(ticket);
    }
    return Result::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "No matching model read is pending"));
}

QString ModelDispatch::materialApprovalLabel(const QString& run, const QString& action) const
{
    if (thread() != QThread::currentThread()) return {};
    const auto a = state_->runs.value(run);
    if (!a || a->released || a->stop.isCancellationRequested()) return {};
    const auto read = a->reads.constFind(action);
    if (read == a->reads.cend()) return {};
    const auto& mat = a->materials[read->materialId];
    return QStringLiteral("%1（%2）\nSHA-256 %3").arg(mat.name, mat.id, QString::fromLatin1(mat.sha256));
}

bool ModelDispatch::approveMaterial(const QString& run, const QString& action, bool allow)
{
    if (thread() != QThread::currentThread()) return false;
    const auto a = state_->runs.value(run);
    if (!a || a->released || a->stop.isCancellationRequested()) return false;
    auto read = a->reads.find(action);
    if (read == a->reads.end()) return false;
    if (allow) read->approved = true;
    else a->reads.erase(read);
    return true;
}

pr::Result<Material> ModelDispatch::checkout(const QString& run, const QString& action, const QString& ticket)
{
    using Result = pr::Result<Material>;
    if (thread() != QThread::currentThread())
        return Result::failure(pr::makeError(pr::ErrorCode::WrongThread, "Checkout requires the owning thread"));
    const auto a = state_->runs.value(run);
    if (!a || a->released || a->stop.isCancellationRequested())
        return Result::failure(pr::makeError(pr::ErrorCode::OperationCancelled, "Material scope retired"));
    const auto read = a->reads.find(action);
    if (read == a->reads.end() || read->ticket != ticket || !read->approved)
        return Result::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "Read has no matching owner approval"));
    const auto mat = a->materials.value(read->materialId);
    a->checkedCalls.insert(read->callId);
    a->reads.erase(read);
    return Result::success(mat);
}

void ModelDispatch::discard(const QString& run, const QString& action, const QString& ticket)
{
    if (thread() != QThread::currentThread()) return;
    const auto a = state_->runs.value(run);
    if (!a) return;
    const auto read = a->reads.find(action);
    if (read != a->reads.end() && read->ticket == ticket) a->reads.erase(read);
}

ports::Task ModelDispatch::generate(ports::ModelStep step, ports::Delta delta, std::shared_ptr<ports::ModelReply> output)
{
    return send(std::move(step), std::move(delta), std::move(output), {});
}

ports::Task ModelDispatch::plan(const QString& id, pr::CancellationToken cancel, std::shared_ptr<ports::PlanReply> plan)
{
    ports::ModelStep step;
    step.runId = id;
    step.cancel = std::move(cancel);
    return send(std::move(step), {}, {}, std::move(plan));
}

ports::Task ModelDispatch::send(ports::ModelStep step, ports::Delta delta, std::shared_ptr<ports::ModelReply> output,
                                std::shared_ptr<ports::PlanReply> plan)
{
    if (thread() != QThread::currentThread())
        return pr::failedTask(pr::makeError(pr::ErrorCode::WrongThread, "Model call requires the owning thread"));
    auto a = state_->runs.value(step.runId);
    if (!a || a->released || state_->closing || (!output && !plan) || a->planning != static_cast<bool>(plan))
        return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Model Run is not admitted"));
    if (a->stop.isCancellationRequested() || step.cancel.isCancellationRequested())
        return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Model request cancelled"));
    if (a->call) return pr::failedTask(pr::makeError(pr::ErrorCode::ConfigConflict, "Model Run is busy"));
    ModelRequest request;
    const auto error = plan ? planningRequest(*a, request) : makeRequest(*a, step, request);
    if (!error.isEmpty()) return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, error.toStdString()));
    auto call = std::make_shared<Call>();
    call->ownerStop = a->stop;
    call->stepStop = step.cancel;
    call->output = std::move(output);
    call->plan = std::move(plan);
    call->delta = std::move(delta);
    call->submitted = std::move(step.continuation);
    for (const auto& tool : step.tools) call->offered.insert(tool.name);
    call->references = std::move(step.referencedMaterials);
    try {
        call->worker = std::thread([call, request = std::move(request), runner = state_->runner] {
            try {
                call->result = runner(request, [call] { return call->cancelled(); }, [call](const QString& chunk) {
                    if (!call->delta) return;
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
