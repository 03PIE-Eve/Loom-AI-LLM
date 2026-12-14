#include <winsock2.h>
#include <ws2tcpip.h>
#include "model_gateway.hpp"
#include <QCoreApplication>
#include <QUuid>
#include <atomic>
#include <chrono>
#include <future>

using namespace loom_ai;

namespace {
struct Socket {
    SOCKET value = INVALID_SOCKET;
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};
struct Winsock {
    ~Winsock() { WSACleanup(); }
};
struct Key {
    QUrl endpoint;
    ~Key() { clearModelCredential(endpoint); }
};
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    Winsock winsock;
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(address);
    if (listener.value == INVALID_SOCKET ||
        bind(listener.value, reinterpret_cast<sockaddr*>(&address), len) ||
        listen(listener.value, 1) || getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &len)) return 1;

    // The local peer accepts TCP but never responds to TLS. No certificate or external network is used.
    const QUrl endpoint(QStringLiteral("https://127.0.0.1:%1/%2").arg(ntohs(address.sin_port))
                        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    if (hasModelCredential(endpoint)) return 1;
    Key cleanup{endpoint};
    if (!saveModelCredential(endpoint, "offline-loopback-test").isEmpty()) return 1;
    ModelRequest request;
    request.config = {ModelProvider::Vllm, "stub", endpoint};
    request.approvedEndpoint = endpoint;
    request.messages.append({"user", "offline probe"});
    std::atomic<bool> stop{false};
    auto call = std::async(std::launch::async, [&] { return runModel(request, [&] { return stop.load(); }, {}); });
    fd_set read{};
    FD_ZERO(&read);
    FD_SET(listener.value, &read);
    timeval timeout{4, 0};
    const int selectable = select(0, &read, nullptr, nullptr, &timeout);
    Socket peer{selectable == 1 ? accept(listener.value, nullptr, nullptr) : INVALID_SOCKET};
    stop.store(true);
    if (call.wait_for(std::chrono::seconds(4)) != std::future_status::ready) return 1;
    return peer.value != INVALID_SOCKET && call.get().status == ModelStatus::Cancelled ? 0 : 1;
}
