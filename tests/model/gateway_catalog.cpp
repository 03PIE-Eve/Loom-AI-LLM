#include "gateway.hpp"
#include "model_gateway.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace pr = plugin_runtime;
namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
using Discovery = pr::Task<QStringList>;

void check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

template<class T>
auto waitFor(const pr::Task<T>& task)
{
    QElapsedTimer timer;
    timer.start();
    while (!task.isReady() && timer.elapsed() < 4500) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    check(task.isReady(), "gateway timed out");
    return task.tryResult();
}

template<class T>
void rejected(const pr::Task<T>& task, pr::ErrorCode code)
{
    const auto result = waitFor(task);
    check(!result->hasValue() && result->error().code == code, "unexpected gateway rejection");
    check(result->error().message.find("synthetic-") == std::string::npos, "credential in error");
}

struct Credentials {
    QUrl a, b;
    ~Credentials() { clearModelCredential(a); clearModelCredential(b); }
};

std::unique_ptr<QTcpSocket> receive(QTcpServer& server, const QString& path, const QByteArray& expected)
{
    check(server.hasPendingConnections() || server.waitForNewConnection(4000), "no catalog request");
    std::unique_ptr<QTcpSocket> peer(server.nextPendingConnection());
    QByteArray request;
    while (!request.contains("\r\n\r\n")) {
        check(request.size() < 32768 && (peer->bytesAvailable() || peer->waitForReadyRead(3000)), "bad headers");
        request += peer->readAll();
    }
    check(request.startsWith("GET " + path.toUtf8() + "/v1/models HTTP/1.1\r\n") &&
          request.endsWith("\r\n\r\n"), "incorrect catalog path, method or body");
    int authorizations = 0;
    for (const auto& line : request.split('\n')) {
        if (!line.toLower().startsWith("authorization:")) continue;
        ++authorizations;
        check(line.mid(line.indexOf(':') + 1).trimmed() == "Bearer " + expected, "wrong credential");
    }
    check(authorizations == (expected.isEmpty() ? 0 : 1), "incorrect authorization count");
    return peer;
}

void respond(QTcpSocket& peer, const QByteArray& body, const QByteArray& status = "200 OK")
{
    const auto response = "HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: " +
                          QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    check(peer.write(response) == response.size(), "could not queue response");
    peer.disconnectFromHost();
}

QByteArray settings(const QTemporaryDir& profile)
{
    QFile file(profile.filePath("loom-ai-model.json"));
    check(file.open(QIODevice::ReadOnly), "no settings file");
    return file.readAll();
}

void exercise()
{
    QTemporaryDir profile;
    QTcpServer server;
    check(profile.isValid() && server.listen(QHostAddress::LocalHost), "cannot create isolated fixture");
    const auto base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    const auto prefix = "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto a = prefix + "/a", b = prefix + "/b";
    const auto first = base + a + "/v1/chat/completions", second = base + b + "/v1/chat/completions";
    check(!hasModelCredential(QUrl(first)) && !hasModelCredential(QUrl(second)), "occupied test scope");
    const Credentials cleanup{QUrl(first), QUrl(second)};
    Gateway gateway(profile.path(), {});
    ModelSettingsPort& legacy = gateway;
    ModelCatalogPort& catalog = gateway;
    check(catalog.supports(first) && catalog.supports("https://[::1]/v1/chat/completions"), "missing loopback support");
    for (const auto& invalid : QStringList{"https://example.invalid/v1/chat/completions",
                                          "http://user@localhost/v1/chat/completions", base + "/v1/models",
                                          first + "?query", first + "#fragment", first + "/"}) {
        check(!catalog.supports(invalid), "unsupported address offered");
        rejected(catalog.discover(invalid, 1, QByteArray("synthetic-unused"), {}), pr::ErrorCode::InvalidArgument);
    }
    check(waitFor(legacy.save({{"initial", first, false, false, 1}, "synthetic-first"}))->hasValue(),
          "failed to set synthetic profile");
    check(saveModelCredential(QUrl(second), "synthetic-second").isEmpty(), "cannot seed second scope");
    const auto saved = settings(profile);
    const auto route = legacy.current();
    check(route.hasCredential && !saved.contains("synthetic-"), "invalid initial credential storage");
    const auto revision = route.revision;
    rejected(catalog.discover(first, revision - 1, QByteArray("synthetic-stale"), {}), pr::ErrorCode::ConfigConflict);
    rejected(catalog.discover(first, revision, QByteArray("synthetic-bad\nkey"), {}), pr::ErrorCode::CallbackFailed);
    pr::CancellationSource stop;
    stop.requestCancel();
    rejected(catalog.discover(first, revision, QByteArray("synthetic-unused"), stop.token()), pr::ErrorCode::OperationCancelled);
    check(!server.hasPendingConnections() && !server.waitForNewConnection(0), "invalid request reached the server");

    const auto verify = [&](Discovery job, const QString& path, const QByteArray& expected) {
        auto peer = receive(server, path, expected);
        respond(*peer, R"({"data":[{"id":"beta"},{"id":"alpha"},{"id":"beta"}]})");
        const auto result = waitFor(job);
        check(result->hasValue() && result->value() == QStringList{"beta", "alpha"}, "wrong catalog result");
    };
    verify(legacy.discover(first, {}), a, "synthetic-first");
    verify(catalog.discover(first, revision, QByteArray{}, {}), a, {});
    verify(catalog.discover(first, revision, QByteArray("synthetic-temporary"), {}), a, "synthetic-temporary");
    verify(catalog.discover(first, revision, std::nullopt, {}), a, "synthetic-first");
    verify(legacy.discover(second, {}), b, {});
    verify(catalog.discover(second, revision, std::nullopt, {}), b, {});
    verify(catalog.discover(second, revision, QByteArray("synthetic-draft"), {}), b, "synthetic-draft");
    for (const auto& bad : {QByteArray(" "), QByteArray("split\\u0000id"), QByteArray(513, 'x')}) {
        const auto job = catalog.discover(first, revision, std::nullopt, {});
        auto peer = receive(server, a, "synthetic-first");
        respond(*peer, R"({"data":[{"id":"x"},{"id":")" + bad + R"("}]})");
        rejected(job, pr::ErrorCode::CallbackFailed);
    }
    {
        const auto job = catalog.discover(first, revision, std::nullopt, {});
        auto peer = receive(server, a, "synthetic-first");
        respond(*peer, "synthetic-error", "302 Found\r\nLocation: " + second.toUtf8());
        rejected(job, pr::ErrorCode::CallbackFailed);
        check(!server.hasPendingConnections() && !server.waitForNewConnection(0), "redirect followed");
    }
    {
        pr::CancellationSource cancel;
        const auto job = catalog.discover(first, revision, QByteArray("synthetic-pending"), cancel.token());
        auto peer = receive(server, a, "synthetic-pending");
        rejected(legacy.save({route, "synthetic-busy"}), pr::ErrorCode::ConfigConflict);
        cancel.requestCancel();
        rejected(job, pr::ErrorCode::OperationCancelled);
    }
    check(saved == settings(profile) && legacy.current().revision == revision, "refresh changed the settings");
    verify(catalog.discover(first, revision, std::nullopt, {}), a, "synthetic-first");
    auto next = route;
    next.endpoint = second;
    check(waitFor(legacy.save({next}))->hasValue(), "could not switch test route");
    verify(catalog.discover(second, legacy.current().revision, std::nullopt, {}), b, "synthetic-second");
    const auto pending = catalog.discover(second, legacy.current().revision, QByteArray("synthetic-stop"), {});
    auto peer = receive(server, b, "synthetic-stop");
    check(waitFor(gateway.drain())->hasValue(), "gateway did not drain");
    rejected(pending, pr::ErrorCode::OperationCancelled);
    check(clearModelCredential(QUrl(first)).isEmpty() && clearModelCredential(QUrl(second)).isEmpty(),
          "synthetic credential cleanup failed");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { exercise(); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
