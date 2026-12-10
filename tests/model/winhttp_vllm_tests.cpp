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
    char buffer[4096];
    while (data.size() < 32768) {
        const int got = recv(peer.fd, buffer, sizeof(buffer), 0);
        if (got <= 0) break;
        data.append(buffer, got);
        const int end = data.indexOf("\r\n\r\n");
        if (end < 0) continue;
        const auto body = QJsonDocument::fromJson(data.mid(end + 4)).object();
        if (!body.isEmpty()) return {data.left(end), body};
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

enum class TokenizerCase { Reply, Cancel, Timeout };

bool measure(const QByteArray& response, int expectedCount = 0, TokenizerCase scenario = TokenizerCase::Reply)
{
    Loopback server;
    const auto request = tokenizerRequest(server);
    if (request.config.endpoint.isEmpty()) return false;
    std::atomic_bool stop{false};
    auto run = std::async(std::launch::async, [&] { return measureLocalContext(request, [&] { return stop.load(); }); });
    const auto peer = server.acceptRequest();
    const auto [headers, body] = receiveRequest(peer);
    QJsonArray expectedMessages;
    for (const auto& message : request.messages)
        expectedMessages.append(QJsonObject{{"role", message.role}, {"content", message.content}});
    const QJsonObject expected{{"model", "token-fixture"}, {"messages", expectedMessages},
                               {"add_generation_prompt", true}, {"return_token_strs", false}};
    if (!headers.startsWith("POST /tokenize HTTP/") || !headers.toLower().contains("content-type: application/json") ||
        body != expected) {
        stop.store(true);
        return false;
    }
    if (scenario == TokenizerCase::Cancel) stop.store(true);
    if (scenario == TokenizerCase::Reply && !sendReply(peer,
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(response.size()) +
        "\r\nConnection: close\r\n\r\n" + response)) {
        stop.store(true);
        return false;
    }
    const auto limit = scenario == TokenizerCase::Timeout ? std::chrono::seconds(7) : std::chrono::seconds(3);
    if (run.wait_for(limit) != std::future_status::ready) {
        stop.store(true);
        return false;
    }
    const auto result = run.get();
    return expectedCount ? result && result->promptTokens == expectedCount && result->contextLimit == 4096 : !result;
}

bool rejectBeforeTokenizing()
{
    Loopback server;
    auto request = tokenizerRequest(server);
    request.approvedEndpoint = QUrl{};
    if (measureLocalContext(request, {})) return false;
    request.approvedEndpoint = request.config.endpoint;
    request.materialIds.append(QStringLiteral("Private"));
    if (measureLocalContext(request, {})) return false;
    request.materialIds.clear();
    request.messages.first().toolCallId = QStringLiteral("tool-id");
    if (measureLocalContext(request, {})) return false;
    request.messages.first().toolCallId.clear();
    request.config.endpoint = server.endpoint(QStringLiteral("/proxy/v1/chat/completions"));
    request.approvedEndpoint = request.config.endpoint;
    return !measureLocalContext(request, {}) && !server.hasConnection(0);
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    const bool ok = request(RequestCase::Text) && request(RequestCase::Redirect) && request(RequestCase::Image) &&
        measure(R"({"count":26,"max_model_len":4096,"tokens":[1,2,3]})", 26) &&
        measure(R"({"count":4097,"max_model_len":4096})", 4097) &&
        measure(R"({"count":2.75,"max_model_len":4096})") &&
        measure(R"({"count":26,"max_model_len":"4096"})") && measure(R"({"count":26})") &&
        measure({}, 0, TokenizerCase::Cancel) && measure({}, 0, TokenizerCase::Timeout) && rejectBeforeTokenizing();
    WSACleanup();
    return ok ? 0 : 1;
}
