#include <winsock2.h>
#include "model_catalog.hpp"
#include "workbench_view.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QThread>
#include <QUuid>
#include <iostream>
#include <stdexcept>

using namespace loom::ai::ui;
using namespace loom_ai;

namespace {
void check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

template<class T> T* get(QWidget& parent, const char* name)
{
    auto* w = parent.findChild<T*>(name);
    check(w != nullptr, name);
    return w;
}

template<class Ready> void wait(Ready ready)
{
    QElapsedTimer timeout;
    timeout.start();
    while (!ready() && timeout.elapsed() < 4000) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    check(ready(), "timed out waiting for model list");
}

struct Socket {
    SOCKET fd;
    explicit Socket(SOCKET raw) : fd(raw) {}
    Socket(Socket&& other) noexcept : fd(other.fd) { other.fd = INVALID_SOCKET; }
    ~Socket() { if (fd != INVALID_SOCKET) closesocket(fd); }
};

struct Server {
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    QUrl chat;
    Server()
    {
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof(local);
        check(listener.fd != INVALID_SOCKET && !bind(listener.fd, reinterpret_cast<sockaddr*>(&local), length)
              && !listen(listener.fd, 3) && !getsockname(listener.fd, reinterpret_cast<sockaddr*>(&local), &length), "listen");
        chat = QUrl(QStringLiteral("http://127.0.0.1:%1/%2/v1/chat/completions")
                    .arg(ntohs(local.sin_port)).arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    }
    bool incoming(int millis = 0) const
    {
        fd_set set; FD_ZERO(&set); FD_SET(listener.fd, &set);
        timeval timeout{millis / 1000, (millis % 1000) * 1000};
        return select(0, &set, nullptr, nullptr, &timeout) == 1;
    }
    Socket request(QPushButton& refresh, const QByteArray& token) const
    {
        refresh.click();
        check(incoming(3000), "client opened loopback socket");
        Socket peer(accept(listener.fd, nullptr, nullptr));
        const int millis = 3000;
        setsockopt(peer.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&millis), sizeof(millis));
        QByteArray bytes;
        char buffer[2048];
        while (!bytes.contains("\r\n\r\n") && bytes.size() < 8192) {
            const int got = recv(peer.fd, buffer, sizeof(buffer), 0);
            check(got > 0, "receive headers");
            bytes.append(buffer, got);
        }
        check(bytes.startsWith("GET " + modelCatalogEndpoint(chat).path().toUtf8() + " HTTP/1.1\r\n")
              && bytes.endsWith("\r\n\r\n") && bytes.toLower().contains("accept: application/json"), "GET correct sibling without body");
        const bool authorized = bytes.toLower().contains("authorization:");
        check(token.isEmpty() ? !authorized : bytes.contains("Authorization: Bearer " + token + "\r\n"), "credentials match chat scope");
        return peer;
    }
};

void reply(Socket& peer, const QByteArray& status, const QByteArray& body, const QByteArray& headers = {})
{
    const auto bytes = "HTTP/1.1 " + status + "\r\n" + headers + "Content-Type: application/json\r\nContent-Length: "
                       + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    check(send(peer.fd, bytes.constData(), bytes.size(), 0) == bytes.size(), "reply");
    shutdown(peer.fd, SD_SEND);
}

void pickerFlow()
{
    Server current, alternate;
    struct Clean { QUrl url; ~Clean(){ clearModelCredential(url); } } cleanup{current.chat};
    check(saveModelCredential(current.chat, "fixture-saved-key").isEmpty(), "temporary scoped credential");
    WorkbenchView view;
    view.setModelSettings({"vllm", "hand-typed", current.chat.toString(), true});
    int saved = 0;
    QObject::connect(&view, &WorkbenchView::modelSettingsRequested, &view, [&]{ ++saved; });
    get<QPushButton>(view, "loomAiModel")->click();
    auto* dialog = get<QDialog>(view, "loomAiModelSettings");
    auto* button = get<QPushButton>(*dialog, "loomAiModelRefresh");
    auto* model = get<QLineEdit>(*dialog, "loomAiModelId");
    auto* endpoint = get<QLineEdit>(*dialog, "loomAiEndpoint");
    auto* models = get<QComboBox>(*dialog, "loomAiModelChoices");
    auto* provider = get<QComboBox>(*dialog, "loomAiProvider");
    auto* status = get<QLabel>(*dialog, "loomAiModelCatalogStatus");
    auto* key = get<QLineEdit>(*dialog, "loomAiApiKey");
    check(button->isEnabled() && !current.incoming(), "opening dialog does not discover automatically");
    auto first = current.request(*button, "fixture-saved-key");
    model->setText("typed-while-loading");
    reply(first, "200 OK", R"({"data":[{"id":"a"},{"id":"b"},{"id":"a"}]})");
    wait([&]{ return button->isEnabled(); });
    check(model->text() == "typed-while-loading" && models->count() == 2 && !saved, "success preserves manual id and deduplicates");
    models->setCurrentIndex(1);
    check(model->text() == "b" && !saved, "choosing a result changes draft setting only");
    auto bad = current.request(*button, "fixture-saved-key");
    reply(bad, "200 OK", R"({"data":[{}]})");
    wait([&]{ return button->isEnabled(); });
    check(models->count() == 2 && model->text() == "b" && status->text().contains(QStringLiteral("失败")), "errors keep choices and model");

    key->setText("fixture-typed");
    auto redirect = current.request(*button, "fixture-typed");
    reply(redirect, "302 Found", {}, "Location: " + modelCatalogEndpoint(alternate.chat).toEncoded() + "\r\n");
    wait([&]{ return button->isEnabled(); });
    check(status->text().contains("302") && !alternate.incoming() && !saved, "catalog never follows redirects");
    auto stale = current.request(*button, "fixture-typed");
    endpoint->setText(alternate.chat.toString());
    wait([&]{ return button->isEnabled(); });
    check(key->text().isEmpty() && status->isHidden() && models->count() == 0 && model->text() == "b",
          "changed endpoint cancels active refresh and discards results");
    auto empty = alternate.request(*button, {});
    reply(empty, "200 OK", R"({"data":[]})");
    wait([&]{ return button->isEnabled(); });
    check(model->text() == "b" && !models->count() && status->text().contains(QStringLiteral("未列出")), "manual id works with empty catalog");
    provider->setCurrentIndex(provider->findData("replay"));
    check(!button->isEnabled() && !model->isEnabled() && !alternate.incoming(), "replay makes no directory requests");
    provider->setCurrentIndex(provider->findData("vllm"));
    endpoint->setText("http://example.invalid/v1/chat/completions");
    check(!button->isEnabled() && model->isEnabled(), "non-loopback rejected; manual editor still available");
    endpoint->setText(alternate.chat.toString());
    auto held = alternate.request(*button, {});
    QElapsedTimer closing;
    closing.start();
    dialog->reject();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(closing.elapsed() < 1500 && !saved, "closing cancels a held request and never saves settings");
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    int result = 0;
    try {
        if (app.arguments().contains("--live")) {
            QElapsedTimer elapsed; elapsed.start();
            const auto actual = discoverLocalModels(defaultVllmEndpoint(), std::nullopt, [&]{ return elapsed.elapsed() > 4000; });
            check(actual.status == ModelStatus::Completed && actual.models.contains("qwen35-4b"), "configured WSL model listed");
            std::cout << "WSL vLLM lists qwen35-4b\n";
        } else pickerFlow();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; result = 1; }
    WSACleanup();
    return result;
}
