#include "transport.hpp"
#include "stream_decoder.hpp"
#include "model_catalog.hpp"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <windows.h>
#include <wincred.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <string>

namespace loom_ai {
namespace {

std::wstring credentialTarget(const QUrl& endpoint)
{
    const auto digest = QCryptographicHash::hash(endpoint.toEncoded(), QCryptographicHash::Sha256).toHex();
    return L"org.loom.ai.llm/vllm/" + QString::fromLatin1(digest).toStdWString();
}

bool validKey(const QByteArray& key)
{
    return !key.isEmpty() && key.size() <= CRED_MAX_CREDENTIAL_BLOB_SIZE &&
           std::all_of(key.cbegin(), key.cend(), [](unsigned char c) { return c >= 33 && c <= 126; });
}

struct EraseCredential {
    void operator()(CREDENTIALW* cred) const {
        if (cred->CredentialBlobSize) SecureZeroMemory(cred->CredentialBlob, cred->CredentialBlobSize);
        CredFree(cred);
    }
};
using Credential = std::unique_ptr<CREDENTIALW, EraseCredential>;
using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
using EventHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

ModelResult errorMessage(const QString& message) { return {ModelStatus::Failed, message, {}, {}}; }
ModelResult cancelledResult() { return {ModelStatus::Cancelled, {}, {}, {}}; }

// WinHTTP owns outstanding send/read buffers up to the session unload event.
enum class RequestKind { Chat, Catalog, Tokenize };
class Transfer {
public:
    Transfer(RequestKind kind, QByteArray body, const Cancelled& stopped)
        : kind_(kind), body_(std::move(body)), stopped_(stopped) {
        if (kind_ == RequestKind::Tokenize)
            deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
    ~Transfer() {
        request_.reset();
        connection_.reset();
        session_.reset();
        if (drained_) WaitForSingleObject(drained_.get(), INFINITE);
    }

    DWORD open(const QUrl& endpoint) {
        notify_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!notify_) return GetLastError();
        session_.reset(WinHttpOpen(L"Loom-AI-LLM/0.1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
        if (!session_) return GetLastError();
        EventHandle drained(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
        if (!drained) return GetLastError();
        HANDLE event = drained.get();
        if (!WinHttpSetOption(session_.get(), WINHTTP_OPTION_UNLOAD_NOTIFY_EVENT, &event, sizeof(event)))
            return GetLastError();
        drained_ = std::move(drained);
        if (!WinHttpSetTimeouts(session_.get(), 10000, 10000, 30000, 120000)) return GetLastError();
        const bool secure = endpoint.scheme() == "https";
        // Keep localhost on a literal loopback peer even with customized DNS.
        const auto host = (endpoint.host() == "localhost" ? QStringLiteral("127.0.0.1") : endpoint.host()).toStdWString();
        connection_.reset(WinHttpConnect(session_.get(), host.c_str(), static_cast<INTERNET_PORT>(endpoint.port(secure ? 443 : 80)), 0));
        if (!connection_) return GetLastError();
        const auto path = endpoint.path(QUrl::FullyEncoded).toStdWString();
        request_.reset(WinHttpOpenRequest(connection_.get(), kind_ == RequestKind::Catalog ? L"GET" : L"POST",
                                           path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, (secure ? WINHTTP_FLAG_SECURE : 0) | WINHTTP_FLAG_ESCAPE_DISABLE));
        if (!request_) return GetLastError();
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(request_.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
            return GetLastError();
        constexpr DWORD events = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                                 WINHTTP_CALLBACK_FLAG_READ_COMPLETE | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR;
        if (WinHttpSetStatusCallback(request_.get(), &callback, events, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
            return GetLastError();
        return ERROR_SUCCESS;
    }

    DWORD start(const QByteArray& key, DWORD& status) {
        std::wstring headers = kind_ == RequestKind::Chat ? L"Content-Type: application/json\r\nAccept: text/event-stream"
                                                          : L"Accept: application/json";
        if (kind_ == RequestKind::Tokenize) headers.append(L"\r\nContent-Type: application/json");
        if (!key.isEmpty()) {
            headers.append(L"\r\nAuthorization: Bearer ");
            headers.reserve(headers.size() + key.size());
            headers.append(key.begin(), key.end());
        }
        const BOOL ok = WinHttpAddRequestHeaders(request_.get(), headers.data(), static_cast<DWORD>(headers.size()), WINHTTP_ADDREQ_FLAG_ADD);
        const DWORD headerError = ok ? ERROR_SUCCESS : GetLastError();
        SecureZeroMemory(headers.data(), headers.size() * sizeof(wchar_t));
        if (headerError) return headerError;
        if (stopped_ && stopped_()) return ERROR_CANCELLED;
        const auto size = static_cast<DWORD>(body_.size());
        DWORD error = wait(WinHttpSendRequest(request_.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                             size ? body_.data() : nullptr, size, size, reinterpret_cast<DWORD_PTR>(this)));
        if (error) return error;
        error = wait(WinHttpReceiveResponse(request_.get(), nullptr));
        if (error) return error;
        DWORD length = sizeof(status);
        return WinHttpQueryHeaders(request_.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                   nullptr, &status, &length, nullptr) ? ERROR_SUCCESS : GetLastError();
    }

    DWORD read(QByteArray& bytes) {
        const auto error = wait(WinHttpReadData(request_.get(), buffer_.data(), static_cast<DWORD>(buffer_.size()), nullptr));
        if (!error) bytes = QByteArray(buffer_.data(), static_cast<int>(received_));
        return error;
    }

    DWORD readBody(QByteArray& response, int limit) {
        for (;;) {
            QByteArray bytes;
            if (const auto error = read(bytes)) return error;
            if (bytes.isEmpty()) return ERROR_SUCCESS;
            if (bytes.size() > limit - response.size()) return ERROR_INSUFFICIENT_BUFFER;
            response += bytes;
        }
    }

private:
    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD size) {
        auto* self = reinterpret_cast<Transfer*>(context);
        self->error_ = status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR ?
                       static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError : ERROR_SUCCESS;
        self->received_ = status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE ? size : 0;
        SetEvent(self->notify_.get());
    }

    DWORD wait(BOOL started) {
        if (!started) return GetLastError();
        for (;;) {
            if (stopped_ && stopped_()) return ERROR_CANCELLED;
            if (deadline_ && std::chrono::steady_clock::now() >= *deadline_) return ERROR_WINHTTP_TIMEOUT;
            const DWORD state = WaitForSingleObject(notify_.get(), stopped_ || deadline_ ? 30 : INFINITE);
            if (state == WAIT_OBJECT_0) return error_;
            if (state != WAIT_TIMEOUT) return GetLastError();
        }
    }

    RequestKind kind_;
    QByteArray body_;
    const Cancelled& stopped_;
    std::optional<std::chrono::steady_clock::time_point> deadline_;
    InternetHandle session_{nullptr, WinHttpCloseHandle}, connection_{nullptr, WinHttpCloseHandle}, request_{nullptr, WinHttpCloseHandle};
    EventHandle notify_{nullptr, CloseHandle}, drained_{nullptr, CloseHandle};
    std::array<char, 16384> buffer_{};
    DWORD error_ = 0, received_ = 0;
};

ModelResult transferError(DWORD code)
{
    if (code == ERROR_CANCELLED) return cancelledResult();
    return errorMessage(QStringLiteral("Model connection failed (WinHTTP %1).").arg(code));
}

ModelResult beginRequest(Transfer& transfer, const QUrl& target, const QUrl& credentialEndpoint,
                         const std::optional<QByteArray>& keyOverride)
{
    CREDENTIALW* raw = nullptr;
    if (!keyOverride && !CredReadW(credentialTarget(credentialEndpoint).c_str(), CRED_TYPE_GENERIC, 0, &raw)
        && GetLastError() != ERROR_NOT_FOUND) return errorMessage(QStringLiteral("Could not check the local model credential."));
    Credential credential(raw);
    const auto stored = raw ? QByteArray::fromRawData(reinterpret_cast<const char*>(raw->CredentialBlob),
                                                      static_cast<int>(raw->CredentialBlobSize)) : QByteArray{};
    const auto& key = keyOverride ? *keyOverride : stored;
    if ((raw || !key.isEmpty()) && !validKey(key)) return errorMessage(QStringLiteral("Invalid model credential."));
    if (const auto error = transfer.open(target)) return transferError(error);
    DWORD status = 0;
    if (const auto error = transfer.start(key, status)) return transferError(error);
    if (status != 200) return errorMessage(QStringLiteral("Model endpoint returned HTTP %1.").arg(status));
    return {ModelStatus::Completed, {}, {}, {}};
}

QString writeCredential(const QUrl& endpoint, const QByteArray& key)
{
    if (!isLocalModelEndpoint(endpoint)) return QStringLiteral("A loopback vLLM endpoint is required.");
    if (!validKey(key)) return QStringLiteral("The model credential is invalid.");
    auto target = credentialTarget(endpoint);
    CREDENTIALW record{};
    record.Type = CRED_TYPE_GENERIC;
    record.TargetName = target.data();
    record.CredentialBlobSize = static_cast<DWORD>(key.size());
    // CredWriteW consumes this blob as input but CREDENTIALW has no const view.
    record.CredentialBlob = reinterpret_cast<BYTE*>(const_cast<char*>(key.constData()));
    record.Persist = CRED_PERSIST_LOCAL_MACHINE;
    const BOOL ok = CredWriteW(&record, 0);
    return ok ? QString{} : QStringLiteral("Windows Credential Manager could not store the model credential.");
}
}

QString saveModelCredential(const QUrl& endpoint, const QString& apiKey)
{
    auto key = apiKey.toUtf8();
    const auto cleanup = qScopeGuard([&key] { if (!key.isEmpty()) SecureZeroMemory(key.data(), key.size()); });
    return writeCredential(endpoint, key);
}

QString clearModelCredential(const QUrl& endpoint)
{
    if (!isLocalModelEndpoint(endpoint)) return QStringLiteral("A loopback vLLM endpoint is required.");
    if (CredDeleteW(credentialTarget(endpoint).c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND)
        return {};
    return QStringLiteral("Windows Credential Manager could not remove the model credential.");
}

QString commitModelSettings(const QUrl& endpoint, const QByteArray& replacement, bool clear,
                            const std::function<QString()>& commit)
{
    if (!clear && replacement.isEmpty()) return commit();
    if (!isLocalModelEndpoint(endpoint) || (clear && !replacement.isEmpty()))
        return QStringLiteral("Invalid model credential change.");
    CREDENTIALW* raw = nullptr;
    if (!CredReadW(credentialTarget(endpoint).c_str(), CRED_TYPE_GENERIC, 0, &raw)
        && GetLastError() != ERROR_NOT_FOUND)
        return QStringLiteral("Could not check the local model credential.");
    Credential previous(raw);
    if (clear && !previous) return commit();
    const auto changed = clear ? clearModelCredential(endpoint) : writeCredential(endpoint, replacement);
    if (!changed.isEmpty()) return changed;
    const auto error = commit();
    if (error.isEmpty()) return {};
    const bool restored = previous ? CredWriteW(previous.get(), 0) != FALSE
                                   : clearModelCredential(endpoint).isEmpty();
    return restored ? error : QStringLiteral("配置保存失败，原有凭据未能恢复，请检查该端点的系统凭据。");
}

bool hasModelCredential(const QUrl& endpoint)
{
    if (!isLocalModelEndpoint(endpoint)) return false;
    CREDENTIALW* raw = nullptr;
    if (!CredReadW(credentialTarget(endpoint).c_str(), CRED_TYPE_GENERIC, 0, &raw)) return false;
    Credential credential(raw);
    return validKey(QByteArray::fromRawData(reinterpret_cast<const char*>(raw->CredentialBlob),
                                             static_cast<int>(raw->CredentialBlobSize)));
}

ModelResult detail::streamVllm(const QUrl& endpoint, QByteArray body, const Cancelled& stopped, const TextDelta& delta,
                               bool strictToolCalls)
{
    if (stopped && stopped()) return cancelledResult();
    if (!isLocalModelEndpoint(endpoint)) return errorMessage(QStringLiteral("The vLLM endpoint must use loopback."));
    Transfer transfer(RequestKind::Chat, std::move(body), stopped);
    const auto started = beginRequest(transfer, endpoint, endpoint, std::nullopt);
    if (started.status != ModelStatus::Completed) return started;
    StreamDecoder stream(delta, strictToolCalls);
    while (!stream.finished()) {
        if (stopped && stopped()) return cancelledResult();
        QByteArray bytes;
        if (const auto error = transfer.read(bytes)) return transferError(error);
        if (bytes.isEmpty() || !stream.consume(bytes)) break;
    }
    if (stopped && stopped()) return cancelledResult();
    return stream.result();
}

bool supportsAgentContext(const ModelConfig& config)
{
    return config.provider == ModelProvider::Vllm && !config.model.trimmed().isEmpty() &&
           isLocalModelEndpoint(config.endpoint) && config.endpoint.path(QUrl::FullyEncoded) == "/v1/chat/completions";
}

namespace {
int positiveTokenCount(const QJsonValue& value)
{
    const auto number = value.toDouble();
    if (number < 1 || number > (std::numeric_limits<int>::max)() || std::trunc(number) != number) return 0;
    return static_cast<int>(number);
}

std::optional<ModelTokenBudget> tokenize(const ModelRequest& request, const Cancelled& stopped)
{
    const auto& config = request.config;
    if (!supportsAgentContext(config)) return {};
    QString error;
    const auto messages = detail::serializeChatMessages(request, error);
    if (!messages) return std::nullopt;
    auto payload = detail::vllmPrompt(request, *messages);
    // Chat Completions defaults to true, while the tokenizer needs the same setting explicitly.
    payload.insert("add_generation_prompt", true);
    payload.insert("return_token_strs", false);
    auto body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    constexpr int maxTextRequestBytes = 1024 * 1024;
    constexpr auto maxAttachedRequestBytes = maxTextRequestBytes + 4 * ((maxModelImageBytes + 2) / 3);
    const bool hasAttachment = request.image || !request.materials.isEmpty();
    if (body.size() > (hasAttachment ? maxAttachedRequestBytes : maxTextRequestBytes)) return std::nullopt;

    auto endpoint = config.endpoint;
    endpoint.setPath(QStringLiteral("/tokenize"));
    Transfer transfer(RequestKind::Tokenize, std::move(body), stopped);
    if (beginRequest(transfer, endpoint, config.endpoint, std::nullopt).status != ModelStatus::Completed)
        return std::nullopt;

    QByteArray response;
    constexpr int maxResponseBytes = 1024 * 1024;
    if (transfer.readBody(response, maxResponseBytes) || (stopped && stopped())) return std::nullopt;
    const auto data = QJsonDocument::fromJson(response).object();
    const auto count = positiveTokenCount(data.value("count"));
    const auto limit = positiveTokenCount(data.value("max_model_len"));
    if (count <= 0 || limit <= 0) return std::nullopt;
    return ModelTokenBudget{count, limit};
}
}

std::optional<ModelTokenBudget> measureLocalContext(const ModelRequest& request, const Cancelled& stopped)
{
    if ((stopped && stopped()) || (request.output != ModelOutput::Text && request.output != ModelOutput::ContextSummary) ||
        request.messages.isEmpty() || request.messages.last().role != "user" || request.materials.size() > 1 ||
        !request.materialIds.isEmpty() || !request.tools.isEmpty()) return {};

    for (const auto& message : request.messages)
        if (message.role == "tool" || !message.toolCallId.isEmpty() || !message.toolCalls.isEmpty()) return {};
    return tokenize(request, stopped);
}

std::optional<ModelTokenBudget> measureAgentContext(const ModelRequest& request, const Cancelled& stopped)
{
    if ((stopped && stopped()) || request.output != ModelOutput::Text || request.messages.isEmpty() ||
        (request.messages.last().role != "user" && request.messages.last().role != "tool")) return {};
    return tokenize(request, stopped);
}

QUrl modelCatalogEndpoint(const QUrl& chatEndpoint)
{
    if (!isLocalModelEndpoint(chatEndpoint)) return {};
    const QString suffix = QStringLiteral("/v1/chat/completions");
    auto encoded = chatEndpoint.toEncoded();
    if (!encoded.endsWith(suffix.toLatin1())) return {};
    encoded.chop(suffix.size());
    return QUrl::fromEncoded(encoded + "/v1/models", QUrl::StrictMode);
}

ModelCatalogResult discoverLocalModels(const QUrl& chatEndpoint, const std::optional<QByteArray>& keyOverride,
                                       const Cancelled& stopped)
{
    const auto endpoint = modelCatalogEndpoint(chatEndpoint);
    if (endpoint.isEmpty()) return {ModelStatus::Failed, QStringLiteral("请填写本机回环 /v1/chat/completions 端点。"), {}};
    if (stopped && stopped()) return {ModelStatus::Cancelled, {}, {}};
    Transfer transfer(RequestKind::Catalog, {}, stopped);
    const auto started = beginRequest(transfer, endpoint, chatEndpoint, keyOverride);
    if (started.status != ModelStatus::Completed) return {started.status, started.error, {}};
    QByteArray response;
    if (const auto error = transfer.readBody(response, 1024 * 1024)) {
        if (error == ERROR_INSUFFICIENT_BUFFER)
            return {ModelStatus::Failed, QStringLiteral("模型目录超过 1 MiB。"), {}};
        const auto failed = transferError(error);
        return {failed.status, failed.error, {}};
    }
    if (stopped && stopped()) return {ModelStatus::Cancelled, {}, {}};
    const auto data = QJsonDocument::fromJson(response).object().value("data");
    if (!data.isArray()) return {ModelStatus::Failed, QStringLiteral("服务返回的模型目录格式无效。"), {}};
    QStringList models;
    QSet<QString> seen;
    for (const auto& model : data.toArray()) {
        const auto id = model.toObject().value("id").toString();
        if (!validModelId(id)) return {ModelStatus::Failed, QStringLiteral("模型目录缺少有效的模型 ID。"), {}};
        if (!seen.contains(id)) { seen.insert(id); models.append(id); }
    }
    return {ModelStatus::Completed, {}, models};
}
}
