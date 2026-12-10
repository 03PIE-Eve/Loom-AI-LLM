#include <winsock2.h>
#include "model_gateway.hpp"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <atomic>
#include <future>

using namespace loom_ai;
namespace {
struct Socket {
    SOCKET fd;
    ~Socket() { if (fd != INVALID_SOCKET) closesocket(fd); }
};

enum class RequestCase { Text, Redirect, Image };

bool request(RequestCase scenario)
{
    Socket server{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(local);
    if (server.fd == INVALID_SOCKET || bind(server.fd, reinterpret_cast<sockaddr*>(&local), length)
        || listen(server.fd, 1) || getsockname(server.fd, reinterpret_cast<sockaddr*>(&local), &length)) return false;
    ModelRequest model;
    const auto route = "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QUrl endpoint(QStringLiteral("http://127.0.0.1:%1%2").arg(ntohs(local.sin_port)).arg(route));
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
    fd_set reads;
    FD_ZERO(&reads);
    FD_SET(server.fd, &reads);
    timeval timeout{4, 0};
    if (select(0, &reads, nullptr, nullptr, &timeout) != 1) { stop.store(true); return false; }
    Socket peer{accept(server.fd, nullptr, nullptr)};
    const DWORD millis = 4000;
    setsockopt(peer.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&millis), sizeof(millis));
    QByteArray data;
    QByteArray headers;
    QJsonObject body;
    char buffer[4096];
    while (body.isEmpty() && data.size() < 32768) {
        const int got = recv(peer.fd, buffer, sizeof(buffer), 0);
        if (got <= 0) { stop.store(true); return false; }
        data.append(buffer, got);
        const int end = data.indexOf("\r\n\r\n");
        if (end < 0) continue;
        headers = data.left(end);
        body = QJsonDocument::fromJson(data.mid(end + 4)).object();
    }
    const QByteArray frames =
        "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":2,\"completion_tokens\":1,\"total_tokens\":3}}\n\n"
        "data: [DONE]\n\n";
    const QByteArray reply = scenario == RequestCase::Redirect ?
        QByteArrayLiteral("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/escaped\r\nContent-Length: 0\r\nConnection: close\r\n\r\n") :
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " + QByteArray::number(frames.size()) +
        "\r\nConnection: close\r\n\r\n" + frames;
    if (send(peer.fd, reply.constData(), reply.size(), 0) != reply.size()) { stop.store(true); return false; }
    shutdown(peer.fd, SD_SEND);
    if (run.wait_for(std::chrono::seconds(5)) != std::future_status::ready) { stop.store(true); return false; }
    const auto result = run.get();
    if (headers.toLower().contains("authorization:") || body.contains("thinking") || body.contains("response_format") ||
        !body.value("stream_options").toObject().value("include_usage").toBool() || !body.value("stream").toBool() ||
        body.value("model") != "fixture" || body.value("messages").toArray() != expectedMessages ||
        body.contains("tools") != !model.tools.isEmpty() || body.value("tools").toArray() != model.tools) return false;
    return scenario == RequestCase::Redirect ? result.status == ModelStatus::Failed && result.error.contains("302") :
           result.status == ModelStatus::Completed && result.text == "ok" && result.usage && result.usage->totalTokens == 3;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    const bool ok = request(RequestCase::Text) && request(RequestCase::Redirect) && request(RequestCase::Image);
    WSACleanup();
    return ok ? 0 : 1;
}
