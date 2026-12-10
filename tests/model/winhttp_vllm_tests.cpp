#include <winsock2.h>
#include "model_gateway.hpp"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <atomic>
#include <chrono>
#include <future>

using namespace loom_ai;
namespace {
struct Socket {
    SOCKET fd;
    ~Socket() { if (fd != INVALID_SOCKET) closesocket(fd); }
};

class Loopback {
public:
    Loopback()
    {
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof(local);
        if (server_.fd != INVALID_SOCKET && !bind(server_.fd, reinterpret_cast<sockaddr*>(&local), length) &&
            !listen(server_.fd, 1) && !getsockname(server_.fd, reinterpret_cast<sockaddr*>(&local), &length))
            port_ = ntohs(local.sin_port);
    }

    QUrl endpoint(const QString& path) const
    {
        return port_ ? QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port_).arg(path)) : QUrl{};
    }

    bool hasConnection(long seconds) const
    {
        fd_set reads;
        FD_ZERO(&reads);
        FD_SET(server_.fd, &reads);
        timeval timeout{seconds, 0};
        return select(0, &reads, nullptr, nullptr, &timeout) == 1;
    }

    Socket acceptRequest() const
    {
        return {hasConnection(4) ? accept(server_.fd, nullptr, nullptr) : INVALID_SOCKET};
    }

private:
    Socket server_{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    unsigned short port_ = 0;
};

struct IncomingRequest {
    QByteArray headers;
    QJsonObject body;
};

IncomingRequest receiveRequest(const Socket& peer)
{
    if (peer.fd == INVALID_SOCKET) return {};
    const DWORD millis = 4000;
    setsockopt(peer.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&millis), sizeof(millis));
    QByteArray data;
    char buffer[16384];
    int end = -1;
    int length = -1;
    while (true) {
        const int got = recv(peer.fd, buffer, sizeof(buffer), 0);
        if (got <= 0) break;
        data.append(buffer, got);
        if (end < 0) {
            end = data.indexOf("\r\n\r\n");
            if (end > 32768 || (end < 0 && data.size() > 32768)) break;
            if (end < 0) continue;
            for (const auto& line : data.left(end).split('\n')) {
                if (!line.toLower().startsWith("content-length:")) continue;
                bool ok = false;
                length = line.mid(sizeof("content-length:") - 1).trimmed().toInt(&ok);
                if (!ok) return {};
                break;
            }
            if (length <= 0 || length > 7 * 1024 * 1024) break;
        }
        if (data.size() >= end + 4 + length)
            return {data.left(end), QJsonDocument::fromJson(data.mid(end + 4, length)).object()};
    }
    return {};
}

bool sendReply(const Socket& peer, const QByteArray& reply)
{
    if (send(peer.fd, reply.constData(), reply.size(), 0) != reply.size()) return false;
    return shutdown(peer.fd, SD_SEND) == 0;
}

enum class RequestCase { Text, Redirect, Image };

bool request(RequestCase scenario)
{
    Loopback server;
    const auto route = "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto endpoint = server.endpoint(route);
    if (endpoint.isEmpty()) return false;
    ModelRequest model;
    model.config = {ModelProvider::Vllm, "fixture", endpoint};
    model.approvedEndpoint = endpoint;
    model.messages = {{"user", "question"}};
    model.tools = {QJsonObject{{"type", "function"}, {"function", QJsonObject{{"name", "read_material"}}}}};
    QJsonArray expectedMessages{QJsonObject{{"role", "user"}, {"content", "question"}}};
    if (scenario == RequestCase::Image) {
        const QByteArray pngBase64 = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=";
        model.config.imageInputEnabled = true;
        model.messages = {{"system", "instructions"}, {"user", "prior question"}, {"assistant", "prior answer"}, {"user", "question"}};
        model.tools = {};
        model.image = ModelImage{QByteArray::fromBase64(pngBase64), "image/png", "fixture", endpoint};
        expectedMessages = {
            QJsonObject{{"role", "system"}, {"content", "instructions"}},
            QJsonObject{{"role", "user"}, {"content", "prior question"}},
            QJsonObject{{"role", "assistant"}, {"content", "prior answer"}},
            QJsonObject{{"role", "user"}, {"content", QJsonArray{
                QJsonObject{{"type", "text"}, {"text", "question"}},
                QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{
                    {"url", QString::fromLatin1("data:image/png;base64," + pngBase64)}
                }}}
            }}}
        };
    }
    std::atomic_bool stop{false};
    auto run = std::async(std::launch::async, [&] { return runModel(model, [&] { return stop.load(); }, {}); });
    const auto peer = server.acceptRequest();
    const auto [headers, body] = receiveRequest(peer);
    if (body.isEmpty()) { stop.store(true); return false; }
    const QByteArray frames =
        "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":2,\"completion_tokens\":1,\"total_tokens\":3}}\n\n"
        "data: [DONE]\n\n";
    const QByteArray reply = scenario == RequestCase::Redirect ?
        QByteArrayLiteral("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/escaped\r\nContent-Length: 0\r\nConnection: close\r\n\r\n") :
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " + QByteArray::number(frames.size()) +
        "\r\nConnection: close\r\n\r\n" + frames;
    if (!sendReply(peer, reply)) { stop.store(true); return false; }
    if (run.wait_for(std::chrono::seconds(5)) != std::future_status::ready) { stop.store(true); return false; }
    const auto result = run.get();
    if (headers.toLower().contains("authorization:") || body.contains("thinking") || body.contains("response_format") ||
        !body.value("stream_options").toObject().value("include_usage").toBool() || !body.value("stream").toBool() ||
        body.value("model") != "fixture" || body.value("messages").toArray() != expectedMessages ||
        body.contains("tools") != !model.tools.isEmpty() || body.value("tools").toArray() != model.tools) return false;
    return scenario == RequestCase::Redirect ? result.status == ModelStatus::Failed && result.error.contains("302") :
           result.status == ModelStatus::Completed && result.text == "ok" && result.usage && result.usage->totalTokens == 3;
}

bool titleWire()
{
    Loopback server;
    const auto endpoint = server.endpoint(QStringLiteral("/v1/chat/completions"));
    const ModelConfig config{ModelProvider::Vllm, QStringLiteral("title-fixture"), endpoint};
    const QString prompt = QStringLiteral("Organize the workshop notes.");
    const auto request = conversationTitleRequest(config, prompt);
    if (!request) return false;

    int deltas = 0;
    std::atomic_bool stop{false};
    auto run = std::async(std::launch::async, [&] {
        return runModel(*request, [&] { return stop.load(); }, [&](const QString&) { ++deltas; });
    });
    const auto peer = server.acceptRequest();
    const auto [headers, body] = receiveRequest(peer);
    const auto messages = body.value("messages").toArray();
    const auto format = body.value("response_format").toObject();
    const auto schema = format.value("json_schema").toObject();
    const QJsonObject user{{"role", "user"}, {"content", prompt}};
    if (!headers.startsWith("POST /v1/chat/completions HTTP/") || messages.size() != 2 ||
        messages.first().toObject().value("role") != "system" || messages.last().toObject() != user ||
        body.value("model") != "title-fixture" || body.contains("tools") || body.value("max_tokens") != 128 ||
        body.value("chat_template_kwargs").toObject().value("enable_thinking") != QJsonValue(false) ||
        format.value("type") != "json_schema" || schema.value("name") != "loom_conversation_title" ||
        !schema.value("strict").toBool() || schema.value("schema").toObject().value("required").toArray() != QJsonArray{"title"}) {
        stop.store(true);
        return false;
    }

    const QByteArray frames =
        "data: {\"choices\":[{\"delta\":{\"content\":\"{\\\"title\\\":\\\"Workshop notes\\\"}\"}}]}\n\n"
        "data: [DONE]\n\n";
    const QByteArray reply = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " +
        QByteArray::number(frames.size()) + "\r\nConnection: close\r\n\r\n" + frames;
    if (!sendReply(peer, reply) || run.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
        stop.store(true);
        return false;
    }
    const auto result = run.get();
    return result.status == ModelStatus::Completed && decodeConversationTitle(result.text) == QStringLiteral("Workshop notes") &&
        deltas == 0 && !server.hasConnection(0);
}

ModelRequest tokenizerRequest(const Loopback& server)
{
    const auto endpoint = server.endpoint(QStringLiteral("/v1/chat/completions"));
    ModelRequest request;
    request.config = {ModelProvider::Vllm, "token-fixture", endpoint};
    request.approvedEndpoint = endpoint;
    request.messages = {{"system", "instructions"}, {"user", "prior question"}, {"assistant", "prior answer"},
                        {"user", QString::fromUtf8("next \xe4\xb8\xad\xe6\x96\x87")}};
    return request;
}

enum class TokenizerCase { Reply, Reject, Cancel, Timeout };
enum class TokenizerInput { Text, Material, Image };

bool measure(const QByteArray& response, int expectedCount = 0, TokenizerCase scenario = TokenizerCase::Reply,
             TokenizerInput input = TokenizerInput::Text)
{
    Loopback server;
    auto request = tokenizerRequest(server);
    if (request.config.endpoint.isEmpty()) return false;
    QJsonArray expectedMessages;
    for (const auto& message : request.messages)
        expectedMessages.append(QJsonObject{{"role", message.role}, {"content", message.content}});
    auto user = expectedMessages.last().toObject();
    if (input == TokenizerInput::Material) {
        const auto text = QString::fromUtf8("fixture \xe4\xb8\xad\xe6\x96\x87\n\"line\"");
        request.materials.append({"notes.md", text, true});
        user.insert("content", request.messages.last().content + "\n\n[notes.md]\n" + text);
    } else if (input == TokenizerInput::Image) {
        // The socket fixture checks the wire boundary using signature bytes and a maximum-size payload.
        QByteArray bytes(static_cast<int>(maxModelImageBytes), 'x');
        bytes.replace(0, 8, "\x89PNG\r\n\x1a\n");
        request.config.imageInputEnabled = true;
        request.image = ModelImage{bytes, "image/png", request.config.model, request.config.endpoint};
        user.insert("content", QJsonArray{
            QJsonObject{{"type", "text"}, {"text", request.messages.last().content}},
            QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{
                {"url", QString::fromLatin1("data:image/png;base64," + bytes.toBase64())}
            }}}
        });
    }
    expectedMessages.replace(expectedMessages.size() - 1, user);
    const QJsonObject expected{{"model", "token-fixture"}, {"messages", expectedMessages},
                               {"add_generation_prompt", true}, {"return_token_strs", false}};

    std::atomic_bool stop{false};
    auto run = std::async(std::launch::async, [&] { return measureLocalContext(request, [&] { return stop.load(); }); });
    const auto peer = server.acceptRequest();
    const auto [headers, body] = receiveRequest(peer);
    if (!headers.startsWith("POST /tokenize HTTP/") || !headers.toLower().contains("content-type: application/json") ||
        body != expected) {
        stop.store(true);
        return false;
    }
    if (scenario == TokenizerCase::Cancel) stop.store(true);
    if (scenario == TokenizerCase::Reply || scenario == TokenizerCase::Reject) {
        const QByteArray status = scenario == TokenizerCase::Reply ? "200 OK" : "400 Bad Request";
        if (!sendReply(peer, "HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: " +
            QByteArray::number(response.size()) + "\r\nConnection: close\r\n\r\n" + response)) {
            stop.store(true);
            return false;
        }
    }
    const auto limit = scenario == TokenizerCase::Timeout ? std::chrono::seconds(7) : std::chrono::seconds(3);
    if (run.wait_for(limit) != std::future_status::ready) {
        stop.store(true);
        return false;
    }
    const auto result = run.get();
    return !server.hasConnection(0) &&
           (expectedCount ? result && result->promptTokens == expectedCount && result->contextLimit == 4096 : !result);
}

bool rejectBeforeTokenizing()
{
    Loopback server;
    auto request = tokenizerRequest(server);
    if (request.config.endpoint.isEmpty()) return false;
    const auto rejected = [&] { return !measureLocalContext(request, {}) && !server.hasConnection(0); };
    request.approvedEndpoint = QUrl{};
    if (!rejected()) return false;
    request.approvedEndpoint = request.config.endpoint;
    request.materialIds.append(QStringLiteral("Private"));
    if (!rejected()) return false;
    request.materialIds.clear();
    request.messages.first().toolCallId = QStringLiteral("tool-id");
    if (!rejected()) return false;
    request.messages.first().toolCallId.clear();

    request.materials.append({"notes.md", "private material", false});
    if (!rejected()) return false;
    request.materials.first().allowModelSend = true;
    request.output = ModelOutput::ContextSummary;
    if (!rejected()) return false;
    auto summary = request;
    summary.config.provider = ModelProvider::Replay;
    if (runModel(summary, {}, {}).status != ModelStatus::Failed) return false;
    request.materials.clear();
    request.image = ModelImage{QByteArrayLiteral("\x89PNG\r\n\x1a\nfixture"), "image/png", request.config.model,
                               request.config.endpoint};
    request.config.imageInputEnabled = true;
    if (!rejected()) return false;
    request.output = ModelOutput::Text;
    request.config.imageInputEnabled = false;
    if (!rejected()) return false;
    request.config.imageInputEnabled = true;
    request.image->approvedModel = "another-model";
    if (!rejected()) return false;
    request.image->approvedModel = request.config.model;
    request.image->approvedEndpoint = QUrl{};
    if (!rejected()) return false;
    request.image.reset();

    request.messages.last().content = QString(1024 * 1024, 'x');
    if (!rejected()) return false;
    request.materials.append({"oversized.md", QString(7 * 1024 * 1024, 'x'), true});
    if (!rejected()) return false;
    request.materials.clear();
    request.messages.last().content = "question";
    request.config.endpoint = server.endpoint(QStringLiteral("/proxy/v1/chat/completions"));
    request.approvedEndpoint = request.config.endpoint;
    return rejected();
}

enum class AgentPrompt { First, Continuation, Material, Image };

bool agentPromptWire(AgentPrompt scenario)
{
    Loopback server;
    auto request = tokenizerRequest(server);
    if (!supportsAgentContext(request.config)) return false;
    QJsonArray messages;
    for (const auto& message : request.messages)
        messages.append(QJsonObject{{"role", message.role}, {"content", message.content}});
    auto question = messages.last().toObject();
    if (scenario == AgentPrompt::Material) {
        request.materials.append({"notes.md", "Approved attachment", true});
        question.insert("content", request.messages.last().content + "\n\n[notes.md]\nApproved attachment");
    } else if (scenario == AgentPrompt::Image) {
        const QByteArray bytes = QByteArrayLiteral("\x89PNG\r\n\x1a\nfixture");
        request.config.imageInputEnabled = true;
        request.image = ModelImage{bytes, "image/png", request.config.model, request.config.endpoint};
        question.insert("content", QJsonArray{
            QJsonObject{{"type", "text"}, {"text", request.messages.last().content}},
            QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{
                {"url", QString::fromLatin1("data:image/png;base64," + bytes.toBase64())}}}}
        });
    } else {
        request.materialIds.append(QStringLiteral("approved-notes"));
        question.insert("content", request.messages.last().content + "\n\nMaterialId: approved-notes");
        const QJsonObject schema{{"type", "object"}, {"additionalProperties", false},
            {"required", QJsonArray{"materialId"}},
            {"properties", QJsonObject{{"materialId", QJsonObject{{"type", "string"}}}}}};
        request.tools.append(QJsonObject{{"type", "function"}, {"function", QJsonObject{
            {"name", "read_material"}, {"description", "Read an approved attachment"}, {"parameters", schema}}}});
    }
    messages.replace(messages.size() - 1, question);
    if (scenario == AgentPrompt::Continuation) {
        const QJsonObject call{{"id", "verified-1"}, {"type", "function"}, {"function", QJsonObject{
            {"name", "read_material"}, {"arguments", R"({"materialId":"approved-notes"})"}}}};
        const QJsonArray calls{call};
        const QString result = QStringLiteral("Verified result\nSecond line");
        request.messages.append({"assistant", {}, {}, calls});
        request.messages.append({"tool", result, "verified-1"});
        messages.append(QJsonObject{{"role", "assistant"}, {"content", QString{}}, {"tool_calls", calls}});
        messages.append(QJsonObject{{"role", "tool"}, {"content", result}, {"tool_call_id", "verified-1"}});
    }

    QJsonObject shared{{"model", request.config.model}, {"messages", messages}};
    if (!request.tools.isEmpty()) shared.insert("tools", request.tools);
    std::atomic_bool stop{false};
    const auto cancelled = [&] { return stop.load(); };
    const auto reply = [](const Socket& peer, const QByteArray& data, const QByteArray& contentType) {
        return sendReply(peer, "HTTP/1.1 200 OK\r\nContent-Type: " + contentType + "\r\nContent-Length: " +
                         QByteArray::number(data.size()) + "\r\nConnection: close\r\n\r\n" + data);
    };
    auto measuring = std::async(std::launch::async, [&] { return measureAgentContext(request, cancelled); });
    const auto tokenizer = server.acceptRequest();
    const auto measured = receiveRequest(tokenizer);
    auto expectedMeasured = shared;
    expectedMeasured.insert("add_generation_prompt", true);
    expectedMeasured.insert("return_token_strs", false);
    if (!measured.headers.startsWith("POST /tokenize HTTP/") || measured.body != expectedMeasured ||
        !reply(tokenizer, R"({"count":342,"max_model_len":4096})", "application/json")) {
        stop.store(true);
        return false;
    }
    const auto budget = measuring.get();
    if (!budget || budget->promptTokens != 342 || budget->contextLimit != 4096) return false;

    auto generating = std::async(std::launch::async, [&] { return runModel(request, cancelled, {}); });
    const auto gen = server.acceptRequest();
    const auto generated = receiveRequest(gen);
    auto expectedGenerated = shared;
    expectedGenerated.insert("stream", true);
    expectedGenerated.insert("stream_options", QJsonObject{{"include_usage", true}});
    const QByteArray frames = "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":342,\"completion_tokens\":1,\"total_tokens\":343}}\n\n"
        "data: [DONE]\n\n";
    // vLLM Chat adds the generation prompt by default; the sibling tokenizer is explicit.
    if (!generated.headers.startsWith("POST /v1/chat/completions HTTP/") || generated.body != expectedGenerated ||
        !reply(gen, frames, "text/event-stream")) {
        stop.store(true);
        return false;
    }
    const auto answer = generating.get();
    return answer.status == ModelStatus::Completed && answer.usage && answer.usage->inputTokens == budget->promptTokens;
}

bool rejectAgentBeforeTokenizing()
{
    Loopback server;
    auto request = tokenizerRequest(server);
    if (!supportsAgentContext(request.config)) return false;
    const auto rejected = [&] { return !measureAgentContext(request, {}) && !server.hasConnection(0); };
    request.approvedEndpoint = QUrl{};
    if (!rejected()) return false;
    request.approvedEndpoint = request.config.endpoint;
    request.materials.append({"unapproved.md", "Private source", false});
    if (!rejected()) return false;
    request.materials.clear();
    request.messages.append({"tool", "Unbound tool result"});
    if (!rejected()) return false;
    request.messages.removeLast();
    request.tools.append(QJsonObject{{"description", QString(1024 * 1024, 'x')}});
    if (!rejected()) return false;
    request.tools = {};
    request.config.provider = ModelProvider::Replay;
    if (supportsAgentContext(request.config) || !rejected()) return false;
    request.config.provider = ModelProvider::Vllm;
    request.config.endpoint = server.endpoint(QStringLiteral("/proxy/v1/chat/completions"));
    request.approvedEndpoint = request.config.endpoint;
    return !supportsAgentContext(request.config) && rejected();
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    const bool ok = request(RequestCase::Text) && request(RequestCase::Redirect) && request(RequestCase::Image) && titleWire() &&
        measure(R"({"count":26,"max_model_len":4096,"tokens":[1,2,3]})", 26) &&
        measure(R"({"count":4097,"max_model_len":4096})", 4097) &&
        measure(R"({"count":58,"max_model_len":4096})", 58, TokenizerCase::Reply, TokenizerInput::Material) &&
        measure(R"({"count":154,"max_model_len":4096})", 154, TokenizerCase::Reply, TokenizerInput::Image) &&
        measure(R"({"count":26,"max_model_len":4096})", 0, TokenizerCase::Reject, TokenizerInput::Image) &&
        measure(R"({"count":2.75,"max_model_len":4096})") &&
        measure(R"({"count":26,"max_model_len":"4096"})") && measure(R"({"count":26})") &&
        measure(R"({"count":2147483648,"max_model_len":4096})") && measure(R"({"count":26,"max_model_len":true})") &&
        measure({}, 0, TokenizerCase::Cancel) && measure({}, 0, TokenizerCase::Timeout) && rejectBeforeTokenizing() &&
        agentPromptWire(AgentPrompt::First) && agentPromptWire(AgentPrompt::Continuation) &&
        agentPromptWire(AgentPrompt::Material) && agentPromptWire(AgentPrompt::Image) && rejectAgentBeforeTokenizing();
    WSACleanup();
    return ok ? 0 : 1;
}
