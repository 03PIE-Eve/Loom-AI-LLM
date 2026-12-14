#include "gateway.hpp"
#include "model_catalog.hpp"
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <atomic>
#include <mutex>
#include <thread>
#include <windows.h>
#include <wincred.h>

namespace pr = plugin_runtime;
namespace loom_ai {
using namespace ports;
namespace {
constexpr auto settingsName = "loom-ai-model.json";

// Keep one owner across validation, thread launch, cancellation and completion.
// QByteArray can share storage with the caller even after a move.
struct ScopedCredential {
    explicit ScopedCredential(std::optional<QByteArray> bytes) : value(std::move(bytes))
    {
        if (value && !value->isEmpty()) value->detach();
    }
    ScopedCredential(ScopedCredential&&) noexcept = default;
    ScopedCredential(const ScopedCredential&) = delete;
    ~ScopedCredential()
    {
        if (value && !value->isEmpty()) SecureZeroMemory(value->data(), value->size());
    }
    std::optional<QByteArray> value;
};

template<class T>
pr::Task<T> rejected(QString message, pr::ErrorCode code = pr::ErrorCode::InvalidArgument)
{
    pr::Promise<T> promise;
    promise.reject(pr::makeError(code, message.toStdString()));
    return promise.task();
}

bool valid(const ModelRoute& route)
{
    return isLocalModelEndpoint(QUrl(route.endpoint, QUrl::StrictMode)) && validModelId(route.model);
}

bool validToolExchange(const GatewayRequest& input)
{
    QSet<QString> names, calls, pending;
    for (const auto& tool : input.tools) {
        if (tool.name.isEmpty() || tool.generation.isEmpty() || names.contains(tool.name) ||
            tool.function.value("name").toString() != tool.name) return false;
        names.insert(tool.name);
    }
    for (const auto& value : input.continuation) {
        const auto row = value.toObject();
        const auto role = row.value("role").toString();
        if (role == "assistant") {
            const auto offered = row.value("tool_calls").toArray();
            if (!pending.isEmpty() || offered.isEmpty() || row.contains("tool_call_id")) return false;
            for (const auto& entry : offered) {
                const auto obj = entry.toObject();
                const auto id = obj.value("id").toString();
                if (id.isEmpty() || calls.contains(id) ||
                    obj.value("function").toObject().value("name").toString().isEmpty()) return false;
                calls.insert(id);
                pending.insert(id);
            }
        } else if (role != "tool" || row.contains("tool_calls") || !row.value("content").isString() ||
                   !pending.remove(row.value("tool_call_id").toString())) return false;
    }
    return pending.isEmpty();
}

ModelRequest toRequest(const GatewayRequest& input)
{
    ModelRequest request;
    request.config = {ModelProvider::Vllm, input.route.model, QUrl(input.route.endpoint), input.route.imageInputEnabled};
    request.approvedEndpoint = request.config.endpoint;
    switch (input.output) {
    case GatewayOutput::Text: request.output = input.summary ? ModelOutput::ContextSummary : ModelOutput::Text; break;
    case GatewayOutput::Plan: request.output = ModelOutput::Plan; break;
    case GatewayOutput::GoalRound: request.output = ModelOutput::GoalRound; break;
    case GatewayOutput::GoalControl: request.output = ModelOutput::GoalControl; break;
    case GatewayOutput::ReminderProposal: request.output = ModelOutput::ReminderProposal; break;
    case GatewayOutput::ConversationTitle: request.output = ModelOutput::ConversationTitle; break;
    case GatewayOutput::WorkflowStage: request.output = ModelOutput::WorkflowStage; break;
    }
    for (const auto& item : input.materials)
        request.materials.append(ModelMaterial{item.name, item.text, true});
    if (input.image) {
        const auto& image = *input.image;
        request.image = ModelImage{image.bytes, image.mime, image.approvedModel, QUrl(image.approvedEndpoint)};
    }
    for (const auto& row : input.messages) request.messages.append(ModelMessage{row.role, row.text, {}, {}});
    request.materialIds = input.materialIds;
    for (const auto& tool : input.tools)
        request.tools.append(QJsonObject{{"type", "function"}, {"function", tool.function}});
    for (const auto& value : input.continuation) {
        const auto row = value.toObject();
        request.messages.append(ModelMessage{row.value("role").toString(), row.value("content").toString(),
            row.value("tool_call_id").toString(), row.value("tool_calls").toArray()});
    }
    return request;
}

template<class T>
struct Operation {
    std::thread thread;
    std::atomic_bool finished{false};
    std::mutex mutex;
    QString buffered;
    std::optional<T> value;
    QString error;
    pr::Promise<T> result;
    ~Operation() { if (thread.joinable()) thread.join(); }
};
}

Gateway::Gateway(QString directory, pr::CancellationToken retirement)
    : file_(QDir(directory).filePath(settingsName)), lifetime_(retirement)
{
    route_.endpoint = defaultVllmEndpoint().toString();
    route_.revision = 1;
    QFile file(file_);
    if (file.open(QIODevice::ReadOnly) && file.size() <= 65536) {
        const auto stored = QJsonDocument::fromJson(file.readAll()).object();
        ModelRoute loaded{stored["model"].toString(), stored["endpoint"].toString(), stored["image"].toBool(), false, 1};
        if (valid(loaded)) route_ = loaded;
    }
}

ModelRoute Gateway::current() const
{
    auto view = route_;
    view.hasCredential = hasModelCredential(QUrl(view.endpoint));
    return view;
}

pr::Task<void> Gateway::save(ModelSettingsChange change)
{
    ScopedCredential key(std::move(change.newCredential));
    auto& next = change.route;
    next.model = next.model.trimmed();
    next.endpoint = next.endpoint.trimmed();
    if (active_ || lifetime_.isCancellationRequested() || stopping_.token().isCancellationRequested() ||
        next.revision != route_.revision)
        return rejected<void>(tr("模型正在使用或设置已变化，请稍后重试。"), pr::ErrorCode::ConfigConflict);
    if (!valid(next) || (change.clearCredential && !key.value->isEmpty()))
        return rejected<void>(tr("请选择有效的本机模型和回环端点。"));
    QSaveFile file(file_);
    const auto bytes = QJsonDocument(QJsonObject{{"model", next.model}, {"endpoint", next.endpoint},
                                                {"image", next.imageInputEnabled}}).toJson(QJsonDocument::Compact);
    if (!QDir().mkpath(QFileInfo(file_).absolutePath()) || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size()) return rejected<void>(file.errorString(), pr::ErrorCode::ConfigIo);
    const auto error = commitModelSettings(QUrl(next.endpoint), *key.value, change.clearCredential,
        [&file] { return file.commit() ? QString{} : file.errorString(); });
    if (!error.isEmpty()) return rejected<void>(error, pr::ErrorCode::ConfigIo);
    next.revision = route_.revision + 1;
    route_ = next;
    return pr::completedTask();
}

template<class T, class Work>
pr::Task<T> Gateway::launch(pr::CancellationToken cancel, Work work, std::function<void(QString)> delta)
{
    auto stopped = [cancel, lifetime = lifetime_, stop = stopping_.token()] {
        return cancel.isCancellationRequested() || lifetime.isCancellationRequested() || stop.isCancellationRequested();
    };
    if (stopped()) return rejected<T>(tr("请求已取消。"), pr::ErrorCode::OperationCancelled);
    auto op = std::make_shared<Operation<T>>();
    auto timer = new QTimer(this);
    timer->setInterval(12);
    connect(timer, &QTimer::timeout, this, [this, timer, op, delta = std::move(delta), stopped]() mutable {
        const auto done = op->finished.load(std::memory_order_acquire);
        QString part;
        {
            std::lock_guard<std::mutex> lock(op->mutex);
            part.swap(op->buffered);
        }
        if (!part.isEmpty() && delta && !stopped()) {
            try { delta(std::move(part)); }
            catch (...) { delta = {}; }
        }
        if (!done) return;
        timer->stop();
        op->thread.join();
        delta = {};
        timer->deleteLater();
        --active_;
        if (stopped()) op->result.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "Request cancelled"));
        else if (!op->value) op->result.reject(pr::makeError(pr::ErrorCode::CallbackFailed, op->error.toStdString()));
        else op->result.resolve(std::move(*op->value));
        if (!active_ && stopping_.token().isCancellationRequested()) drained_.resolve();
    });
    try {
        op->thread = std::thread([state = op.get(), work = std::move(work), stopped] {
            try {
                state->value = work(stopped, [state](const QString& part) {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->buffered += part;
                }, state->error);
            } catch (...) { state->error = QStringLiteral("Model transport failed"); }
            state->finished.store(true, std::memory_order_release);
        });
    } catch (...) {
        delete timer;
        return rejected<T>(tr("无法启动模型工作线程。"), pr::ErrorCode::ActivationFailed);
    }
    ++active_;
    timer->start();
    return op->result.task();
}

bool Gateway::accepts(const GatewayRequest& request) const
{
    const auto& selected = request.route;
    if (request.output != GatewayOutput::Text) {
        if (request.summary || request.image || !request.materials.isEmpty() || !request.materialIds.isEmpty()) return false;
        if (request.output != GatewayOutput::GoalControl &&
            (!request.tools.isEmpty() || !request.continuation.isEmpty())) return false;
    }
    if (!request.tools.isEmpty() || !request.continuation.isEmpty() || !request.materialIds.isEmpty()) {
        if (request.summary || request.image || !request.materials.isEmpty() || !validToolExchange(request)) return false;
    }
    for (const auto& message : request.messages)
        if (message.role != "user" && message.role != "assistant" && message.role != "system") return false;
    if ((request.summary && (!request.materials.isEmpty() || request.image)) || request.materials.size() > 1)
        return false;
    for (const auto& item : request.materials)
        if (item.approvedEndpoint != selected.endpoint) return false;
    if (request.image && (!selected.imageInputEnabled || !request.materials.isEmpty() ||
        request.image->approvedModel != selected.model || request.image->approvedEndpoint != selected.endpoint))
        return false;
    return valid(selected) && selected.revision == route_.revision && selected.model == route_.model &&
           selected.endpoint == route_.endpoint && selected.imageInputEnabled == route_.imageInputEnabled &&
           !request.messages.isEmpty();
}

pr::Task<QStringList> Gateway::discover(QString endpoint, pr::CancellationToken cancel)
{
    return discover(std::move(endpoint), route_.revision, std::nullopt, cancel);
}

bool Gateway::supports(const QString& endpoint) const
{
    return modelCatalogEndpoint(QUrl(endpoint, QUrl::StrictMode)).isValid();
}

pr::Task<QStringList> Gateway::discover(QString endpoint, quint64 settingsRevision,
                                        std::optional<QByteArray> credentialOverride, pr::CancellationToken cancel)
{
    ScopedCredential key(std::move(credentialOverride));
    if (settingsRevision != route_.revision)
        return rejected<QStringList>(tr("模型设置已变化，请重新打开设置。"), pr::ErrorCode::ConfigConflict);
    const QUrl url(endpoint, QUrl::StrictMode);
    if (!modelCatalogEndpoint(url).isValid()) return rejected<QStringList>(tr("此端点不支持本机模型发现。"));
    // A draft endpoint must not select any stored credential, even one saved
    // for that exact endpoint during an earlier session.
    if (!key.value && endpoint != route_.endpoint) key.value.emplace();
    return launch<QStringList>(cancel, [url, key = std::move(key)](const Cancelled& stopped, const TextDelta&, QString& error)
        -> std::optional<QStringList> {
        auto result = discoverLocalModels(url, key.value, stopped);
        if (result.status == ModelStatus::Completed) return result.models;
        error = result.error;
        return {};
    });
}

pr::Task<GatewayReply> Gateway::generate(GatewayRequest input, std::function<void(QString)> delta)
{
    if (!accepts(input)) return rejected<GatewayReply>(tr("模型未配置、路由已更改或消息为空。"));
    auto wire = toRequest(input);
    if (input.output == GatewayOutput::ConversationTitle) {
        if (input.messages.size() != 1 || input.messages.front().role != "user")
            return rejected<GatewayReply>(tr("自动标题只接受首条提问。"));
        auto title = conversationTitleRequest(wire.config, input.messages.front().text);
        if (!title) return rejected<GatewayReply>(tr("该模型或提问不支持自动标题。"));
        wire = std::move(*title);
    }
    return launch<GatewayReply>(input.cancel, [request = std::move(wire)](const Cancelled& stopped,
        const TextDelta& receive, QString& error) -> std::optional<GatewayReply> {
        auto result = runModel(request, stopped, receive);
        if (result.status == ModelStatus::Failed) {
            error = result.error;
            return {};
        }
        if (request.output == ModelOutput::ConversationTitle && result.status == ModelStatus::Completed) {
            auto title = decodeConversationTitle(result.text);
            if (!title) {
                error = QStringLiteral("模型未返回有效的会话标题。");
                return {};
            }
            result.text = std::move(*title);
        }
        QSet<QString> names, ids;
        for (const auto& tool : request.tools)
            names.insert(tool.toObject().value("function").toObject().value("name").toString());
        for (const auto& value : result.toolCalls) {
            const auto call = value.toObject();
            const auto id = call.value("id").toString();
            const auto name = call.value("function").toObject().value("name").toString();
            if (id.isEmpty() || ids.contains(id) || !names.contains(name)) {
                error = QStringLiteral("模型返回了未提供或重复的工具调用。");
                return {};
            }
            ids.insert(id);
        }
        return GatewayReply{result.text, result.usage ? result.usage->inputTokens : 0,
                            result.usage ? result.usage->outputTokens : 0, result.status == ModelStatus::Cancelled,
                            result.toolCalls};
    }, std::move(delta));
}

pr::Task<TokenBudget> Gateway::measure(GatewayRequest input)
{
    if (!accepts(input)) return rejected<TokenBudget>(tr("请核对模型和消息。"));
    return launch<TokenBudget>(input.cancel, [request = toRequest(input)](const Cancelled& stopped,
        const TextDelta&, QString& error) -> std::optional<TokenBudget> {
        const bool agent = !request.tools.isEmpty() || !request.materialIds.isEmpty() || request.messages.last().role == "tool";
        const auto budget = agent ? measureAgentContext(request, stopped) : measureLocalContext(request, stopped);
        if (budget) return TokenBudget{budget->promptTokens, budget->contextLimit};
        error = QStringLiteral("The local model did not report a context budget");
        return {};
    });
}

pr::Task<void> Gateway::drain()
{
    stopping_.requestCancel();
    if (!active_) drained_.resolve();
    return drained_.task();
}

pr::Result<void> removeGatewayData(const QString& directory)
{
    using Result = pr::Result<void>;
    DWORD count = 0;
    PCREDENTIALW* records = nullptr;
    if (CredEnumerateW(L"org.loom.ai.llm/vllm/*", 0, &count, &records)) {
        const QRegularExpression owned(QStringLiteral("\\Aorg\\.loom\\.ai\\.llm/vllm/[0-9a-f]{64}\\z"));
        bool failed = false;
        for (DWORD i = 0; i < count; ++i) {
            auto record = records[i];
            if (record->Type == CRED_TYPE_GENERIC && owned.match(QString::fromWCharArray(record->TargetName)).hasMatch()
                && !CredDeleteW(record->TargetName, CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND) failed = true;
            if (record->CredentialBlobSize) SecureZeroMemory(record->CredentialBlob, record->CredentialBlobSize);
        }
        CredFree(records);
        if (failed) return Result::failure(pr::makeError(pr::ErrorCode::CleanupFailed,"Cannot remove gateway credentials"));
    } else if (GetLastError() != ERROR_NOT_FOUND)
        return Result::failure(pr::makeError(pr::ErrorCode::CleanupFailed,"Cannot enumerate gateway credentials"));
    QFile file(QDir(directory).filePath(settingsName));
    if (file.exists() && !file.remove())
        return Result::failure(pr::makeError(pr::ErrorCode::CleanupFailed, file.errorString().toStdString()));
    return Result::success();
}
}
