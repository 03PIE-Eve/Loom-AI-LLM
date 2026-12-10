#include "context_summary.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <atomic>
#include <future>
#include <iostream>

using namespace loom_ai;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

namespace {
void test()
{
    QTcpServer server;
    CHECK(server.listen(QHostAddress::LocalHost));
    ContextSummaryRequest request;
    request.conversationId = "private-session-id";
    request.config = {ModelProvider::Vllm, "fixture", QUrl(QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort()))};
    request.turns = {{"private-run-id", "Which station will handle the old blue notebooks?", "The Blue Water station is assigned."},
                     {"another-run-id", "What is the next task for our team?", "Check every notebook cover before Friday."}};
    auto rejected = [&](const ContextSummaryRequest& invalid) {
        QElapsedTimer timer;
        timer.start();
        const auto result = summarizeLocalContext(invalid, [&] { return timer.elapsed() > 1000; });
        CHECK(result.status == ModelStatus::Failed && result.text.isEmpty() && !server.waitForNewConnection(0));
    };
    rejected(request);
    request.consent = contextSummaryScope(request);
    CHECK(request.consent->digest == contextSummaryDigest(request.conversationId, request.turns));
    auto changed = request; changed.turns[0].answer += "private addition"; rejected(changed);
    changed = request; changed.config.model = "different"; rejected(changed);
    changed = request; changed.config.endpoint.setPath("/changed"); rejected(changed);
    changed = request; changed.conversationId += "x"; rejected(changed);
    changed = request; changed.turns.swapItemsAt(0, 1); rejected(changed);
    changed = request; changed.consent->runIds.removeLast(); rejected(changed);
    changed = request; changed.config.provider = ModelProvider::Replay; rejected(changed);
    changed = request; changed.config.endpoint = QUrl("https://invalid.example/v1/chat/completions");
    changed.consent = contextSummaryScope(changed); rejected(changed);
    changed = request; changed.turns[1].runId = changed.turns[0].runId;
    changed.consent = contextSummaryScope(changed); rejected(changed);
    CHECK(summarizeLocalContext(request, [] { return true; }).status == ModelStatus::Cancelled);
    QString preparationError = "outdated error";
    CHECK(!prepareContextSummary(request, [] { return true; }, preparationError) && preparationError.isEmpty());
    CHECK(!server.waitForNewConnection(0));

    auto incremental = request;
    incremental.priorSummary = QStringLiteral("以前确认：Blue Water station will keep the notebooks and send a report.");
    rejected(incremental); // The manual consent covers only the raw turns.
    incremental.consent = contextSummaryScope(incremental);
    CHECK(incremental.consent->runIds == request.consent->runIds && incremental.consent->digest != request.consent->digest);
    changed = incremental; changed.priorSummary += " Changed notes."; rejected(changed);
    changed = incremental; changed.priorSummary.clear(); rejected(changed);
    changed = incremental; changed.turns[0].answer += " Changed answer."; rejected(changed);
    changed = incremental; changed.priorSummary = QString(8193, QLatin1Char('x'));
    changed.consent = contextSummaryScope(changed); rejected(changed);
    changed = incremental; changed.priorSummary.append(QChar::Null);
    changed.consent = contextSummaryScope(changed); rejected(changed);
    changed = incremental; changed.turns[0].prompt = QString(256 * 1024, QLatin1Char('x'));
    changed.consent = contextSummaryScope(changed); rejected(changed);
    changed = incremental; changed.turns[0].prompt = QString(140 * 1024, QLatin1Char('"'));
    changed.consent = contextSummaryScope(changed); rejected(changed);

    auto serve = [&](const QString& answer, bool cancel = false) {
        std::atomic_bool stop{false};
        auto call = std::async(std::launch::async, [&] {
            QElapsedTimer timer;
            timer.start();
            return summarizeLocalContext(request, [&] { return stop.load() || timer.elapsed() > 5000; });
        });
        CHECK(server.waitForNewConnection(3500));
        std::unique_ptr<QTcpSocket> socket(server.nextPendingConnection());
        QByteArray data;
        QJsonObject body;
        while (body.isEmpty() && data.size() < 32768) {
            CHECK(socket->bytesAvailable() || socket->waitForReadyRead(3500));
            data += socket->readAll();
            const auto split = data.indexOf("\r\n\r\n");
            if (split >= 0) body = QJsonDocument::fromJson(data.mid(split + 4)).object();
        }
        CHECK(body.value("response_format").toObject().value("json_schema").toObject().value("name") == "loom_context_summary");
        const auto messages = body.value("messages").toArray();
        CHECK(messages.size() == 2 && messages.at(1).toObject().value("role") == "user" && !body.contains("tools"));
        const auto prepared = prepareContextSummary(request, {}, preparationError);
        CHECK(prepared && preparationError.isEmpty() && prepared->messages.size() == 2 &&
              prepared->messages[1].content == messages.at(1).toObject().value("content").toString());
        const auto payload = QJsonDocument::fromJson(prepared->messages[1].content.toUtf8());
        QJsonArray records;
        if (request.priorSummary.isEmpty()) {
            CHECK(payload.isArray());
            records = payload.array();
        } else {
            const auto object = payload.object();
            CHECK(object.size() == 2 && object.value("previous_summary") == request.priorSummary);
            records = object.value("turns").toArray();
        }
        CHECK(records.size() == 2 && records.at(1).toObject().size() == 2 &&
              records.at(1).toObject().value("answer") == request.turns[1].answer);
        CHECK(!data.contains("private-session-id") && !data.contains("private-run-id") && !data.contains(request.consent->digest));
        if (cancel) stop.store(true);
        else {
            const QJsonObject delta{{"delta",QJsonObject{{"content",answer}}}};
            const auto chunk = QJsonDocument(QJsonObject{{"choices",QJsonArray{delta}}}).toJson(QJsonDocument::Compact);
            const auto frames = "data: " + chunk + "\n\ndata: [DONE]\n\n";
            const auto reply = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " +
                QByteArray::number(frames.size()) + "\r\nConnection: close\r\n\r\n" + frames;
            CHECK(socket->write(reply) == reply.size());
            CHECK(!socket->bytesToWrite() || socket->waitForBytesWritten(2000));
        }
        CHECK(call.wait_for(std::chrono::seconds(4)) == std::future_status::ready);
        return call.get();
    };
    auto ok = serve(R"({"summary":"Blue Water checks covers before Friday."})");
    CHECK(ok.status == ModelStatus::Completed && ok.text == "Blue Water checks covers before Friday.");
    CHECK(serve("no JSON").status == ModelStatus::Failed);
    CHECK(serve(R"({"summary":"short","secret":"x"})").status == ModelStatus::Failed);
    CHECK(serve(R"({"summary":"short","summary":"other"})").status == ModelStatus::Failed);
    const auto quoted = serve(R"({"summary":"Blue, then \"green\"."})");
    CHECK(quoted.text == "Blue, then \"green\".");
    CHECK(serve(R"({"summary":"  "})").status == ModelStatus::Failed);
    CHECK(serve(QStringLiteral("{\"summary\":\"") + QString(8193, 'x') + "\"}").status == ModelStatus::Failed);
    CHECK(serve(QStringLiteral("{\"summary\":\"") + QString(500, 'x') + "\"}").status == ModelStatus::Failed);
    CHECK(serve({}, true).status == ModelStatus::Cancelled);

    request = std::move(incremental);
    ok = serve(R"({"summary":"Blue Water keeps the notebooks, checks covers before Friday, and will report."})");
    CHECK(ok.status == ModelStatus::Completed && ok.text == "Blue Water keeps the notebooks, checks covers before Friday, and will report.");
    int rawBytes = 0;
    for (const auto& turn : request.turns)
        rawBytes += turn.prompt.toUtf8().size() + turn.answer.toUtf8().size();
    const auto outputOfSize = [](int length) {
        return QString::fromUtf8(QJsonDocument(QJsonObject{{"summary", QString(length, QLatin1Char('x'))}})
                                     .toJson(QJsonDocument::Compact));
    };
    CHECK(serve(outputOfSize(rawBytes)).status == ModelStatus::Completed);
    CHECK(serve(outputOfSize(rawBytes + request.priorSummary.toUtf8().size())).status == ModelStatus::Failed);
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { test(); } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
