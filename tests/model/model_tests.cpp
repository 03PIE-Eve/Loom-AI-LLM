#include "model_gateway.hpp"
#include "reminder_proposal_request.hpp"
#include "stream_decoder.hpp"
#include <QCoreApplication>
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <atomic>
#include <future>

using namespace loom_ai;
#define VERIFY(condition) do { if (!(condition)) { qCritical() << __LINE__ << #condition; return false; } } while (false)

static bool direct()
{
    ModelRequest request;
    request.messages.append({"user", QStringLiteral("设计问题")});
    request.materials.append({"design", "sample", false});
    int deltas = 0;
    const auto count = [&](const QString&) { ++deltas; };
    VERIFY(runModel(request, {}, count).status == ModelStatus::Failed);
    VERIFY(deltas == 0);
    request.materials.first().allowModelSend = true;
    QString chunks;
    auto result = runModel(request, {}, [&](const QString& part) { chunks += part; });
    VERIFY(result.status == ModelStatus::Completed && result.text == chunks);
    VERIFY(chunks.contains("sample") && result.toolCalls.isEmpty());

    result = runModel(request, [&] { return deltas == 1; }, count);
    VERIFY(result.status == ModelStatus::Cancelled && deltas == 1);
    VERIFY(runModel(request, {}, {}).status == ModelStatus::Completed);
    VERIFY(runModel(request, [] { return true; }, count).status == ModelStatus::Cancelled);
    VERIFY(deltas == 1);
    return true;
}

static bool permissions()
{
    ModelRequest request;
    request.config = {ModelProvider::Vllm, "configured", defaultVllmEndpoint()};
    request.messages.append({"user", "hi"});
    auto result = runModel(request, {}, {});
    VERIFY(result.status == ModelStatus::Failed && result.error.contains("approved"));
    request.approvedEndpoint = QUrl("https://other.invalid/chat/completions");
    VERIFY(runModel(request, {}, {}).error.contains("approved"));
    request.approvedEndpoint = request.config.endpoint;
    request.materials.append({"private", "PRIVATE-CONTENT", false});
    result = runModel(request, {}, {});
    VERIFY(result.status == ModelStatus::Failed && result.error.contains("Material"));
    VERIFY(!result.error.contains("PRIVATE-CONTENT"));
    request.config.endpoint = QUrl("http://not-local.invalid/chat/completions");
    request.approvedEndpoint = request.config.endpoint;
    VERIFY(runModel(request, {}, {}).error.contains("approved"));
    VERIFY(!saveModelCredential(request.config.endpoint, "invalid").isEmpty());
    VERIFY(!saveModelCredential(defaultVllmEndpoint(), "line\nbreak").isEmpty());
    VERIFY(isLocalModelEndpoint(defaultVllmEndpoint()) && isLocalModelEndpoint(QUrl("https://localhost/v1/chat/completions")));
    VERIFY(isLocalModelEndpoint(QUrl("http://[::1]/v1/chat/completions")) && isLocalModelEndpoint(QUrl("http://127.1.2.3/test")));
    VERIFY(!isLocalModelEndpoint(QUrl("http://127.0.0.1.evil.invalid/v1/chat/completions")));
    VERIFY(!isLocalModelEndpoint(QUrl("http://localhost@other.invalid/v1/chat/completions")));
    VERIFY(!isLocalModelEndpoint(QUrl("http://localhost/v1/chat/completions?url=foo")));
    return true;
}

static bool imagePermissions()
{
    ModelRequest request;
    const QUrl endpoint("http://127.0.0.1:1/v1/chat/completions");
    request.config = {ModelProvider::Vllm, "configured", endpoint, true};
    request.approvedEndpoint = endpoint;
    request.messages.append({"user", "Describe this image."});
    request.image = ModelImage{QByteArrayLiteral("\x89PNG\r\n\x1a\nPRIVATE-IMAGE"), "image/png", "configured", endpoint};
    const auto rejected = [](const ModelRequest& denied, const QString& reason) {
        int deltas = 0;
        const auto result = runModel(denied, {}, [&](const QString&) { ++deltas; });
        return result.status == ModelStatus::Failed && result.error.contains(reason) &&
               !result.error.contains("PRIVATE-IMAGE") && deltas == 0;
    };

    auto denied = request;
    denied.config.imageInputEnabled = false;
    VERIFY(rejected(denied, QStringLiteral("未启用图片")));
    denied = request;
    denied.config.provider = ModelProvider::Replay;
    VERIFY(rejected(denied, QStringLiteral("未启用图片")));
    denied = request;
    denied.config.model = "different-model";
    VERIFY(rejected(denied, QStringLiteral("重新确认图片")));
    denied = request;
    denied.config.endpoint = QUrl("http://127.0.0.1:1/changed");
    denied.approvedEndpoint = denied.config.endpoint;
    VERIFY(rejected(denied, QStringLiteral("重新确认图片")));
    denied = request;
    denied.config.endpoint = QUrl("https://remote.invalid/v1/chat/completions");
    denied.approvedEndpoint = denied.config.endpoint;
    denied.image->approvedEndpoint = denied.config.endpoint;
    VERIFY(rejected(denied, QStringLiteral("approved")));

    denied = request;
    denied.output = ModelOutput::Plan;
    VERIFY(rejected(denied, QStringLiteral("直接问答")));
    denied = request;
    denied.tools.append(QJsonObject{{"type", "function"}});
    VERIFY(rejected(denied, QStringLiteral("直接问答")));
    denied = request;
    denied.messages.prepend({"tool", "old result", "prior-action"});
    VERIFY(rejected(denied, QStringLiteral("直接问答")));
    denied = request;
    denied.messages.append({"assistant", "old answer"});
    VERIFY(rejected(denied, QStringLiteral("直接问答")));
    denied = request;
    denied.materialIds.append("prior-material");
    VERIFY(rejected(denied, QStringLiteral("直接问答")));
    denied = request;
    denied.materials.append({"test", "text", true});
    VERIFY(rejected(denied, QStringLiteral("直接问答")));

    denied = request;
    denied.image->mimeType = "image/svg+xml";
    VERIFY(rejected(denied, QStringLiteral("PNG 或 JPEG")));
    denied.image->mimeType = "image/jpeg";
    VERIFY(rejected(denied, QStringLiteral("PNG 或 JPEG")));
    denied = request;
    denied.image->bytes.clear();
    VERIFY(rejected(denied, QStringLiteral("PNG 或 JPEG")));
    denied.image->bytes = request.image->bytes + QByteArray(static_cast<int>(maxModelImageBytes), 'x');
    VERIFY(rejected(denied, QStringLiteral("PNG 或 JPEG")));
    VERIFY(runModel(request, [] { return true; }, {}).status == ModelStatus::Cancelled);
    return true;
}

static bool conversationTitles()
{
    const auto endpoint = QUrl(QStringLiteral("http://127.0.0.1:1/v1/chat/completions"));
    const ModelConfig config{ModelProvider::Vllm, QStringLiteral("fixture"), endpoint};
    const QString prefix(1023, QLatin1Char('x'));
    const QString supplementary = QString::fromUtf8("\xf0\x9f\x8c\xbf");
    const auto request = conversationTitleRequest(config, prefix + supplementary + QStringLiteral("tail"));
    VERIFY(request && request->approvedEndpoint == endpoint && request->config.model == config.model);
    VERIFY(request->output == ModelOutput::ConversationTitle && request->messages.size() == 2);
    VERIFY(request->messages.last().role == "user" && request->messages.last().content == prefix);
    VERIFY(!conversationTitleRequest(config, QStringLiteral(" \n")));
    VERIFY(!conversationTitleRequest(ModelConfig{ModelProvider::Replay, "fixture", endpoint}, "proposal"));
    VERIFY(!conversationTitleRequest(ModelConfig{ModelProvider::Vllm, "fixture", QUrl("http://localhost/proxy/v1/chat/completions")},
                                     "proposal"));
    VERIFY(!conversationTitleRequest(ModelConfig{ModelProvider::Vllm, "fixture", QUrl("http://remote.invalid/v1/chat/completions")},
                                     "proposal"));

    const auto rejected = [](const ModelRequest& invalid) {
        const auto result = runModel(invalid, {}, {});
        return result.status == ModelStatus::Failed && result.error.contains(QStringLiteral("首条提问"));
    };
    auto invalid = *request;
    invalid.messages.append({"assistant", "unapproved answer"});
    VERIFY(rejected(invalid));
    invalid = *request;
    invalid.materials.append({"document", "unapproved title material", true});
    VERIFY(rejected(invalid));
    invalid = *request;
    invalid.messages.last().content += QStringLiteral("too long");
    VERIFY(rejected(invalid));
    invalid = *request;
    invalid.image = ModelImage{QByteArray(32, 'x'), "image/png", config.model, endpoint};
    VERIFY(rejected(invalid));

    const auto quotedTitle = decodeConversationTitle(QString::fromUtf8(R"({"title":"  设计, \"方案\"  "})"));
    VERIFY(quotedTitle == QStringLiteral("设计, \"方案\""));
    for (const auto& malformed : {R"(["title"])", R"({"title":42})", R"({"title":" "})",
                                  R"({"title":"ok","title":"other"})", R"({"title":"ok","other":true})",
                                  R"({"title":"two\nlines"})", R"({"title":"nul\u0000here"})",
                                  R"({"title":"two\u2028lines"})", R"({"title":"ok"} {})"}) {
        VERIFY(!decodeConversationTitle(QString::fromLatin1(malformed)));
    }
    const auto encodedTitle = [](const QString& title) {
        return QString::fromUtf8(QJsonDocument(QJsonObject{{"title", title}}).toJson(QJsonDocument::Compact));
    };
    const QString title(62, QLatin1Char('x'));
    VERIFY(decodeConversationTitle(encodedTitle(title + supplementary)) == title + supplementary);
    VERIFY(!decodeConversationTitle(encodedTitle(title + supplementary + QLatin1Char('x'))));
    return true;
}

static bool independentCalls()
{
    ModelRequest first, second;
    first.messages.append({"user", "first question"});
    second.messages.append({"user", "second question"});
    std::atomic<bool> stop{false};
    std::promise<void> started;
    std::promise<void> resume;
    auto released = resume.get_future();
    auto cancelled = std::async(std::launch::async, [&] {
        bool signaled = false;
        return runModel(first, [&] { return stop.load(); }, [&](const QString&) {
            if (!signaled) { signaled = true; started.set_value(); released.wait(); }
        });
    });
    started.get_future().wait();
    auto completed = std::async(std::launch::async, [&] { return runModel(second, {}, {}); });
    stop.store(true);
    resume.set_value();
    VERIFY(cancelled.get().status == ModelStatus::Cancelled);
    const auto answer = completed.get();
    VERIFY(answer.status == ModelStatus::Completed && answer.text.contains("second question"));
    return true;
}

static bool credentialScope()
{
    const auto path = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QUrl a(QStringLiteral("http://127.0.0.1/%1/a").arg(path));
    const QUrl b(QStringLiteral("http://127.0.0.1/%1/b").arg(path));
    struct Clean { QUrl endpoint; ~Clean() { clearModelCredential(endpoint); } } clean{a};
    VERIFY(!hasModelCredential(a) && !hasModelCredential(b));
    const auto fail = [] { return QStringLiteral("simulated write failure"); };
    VERIFY(commitModelSettings(a, "temporary-test-token", false, fail) == fail());
    VERIFY(!hasModelCredential(a));
    VERIFY(saveModelCredential(a, "offline-test-token").isEmpty());
    VERIFY(hasModelCredential(a) && !hasModelCredential(b));
    VERIFY(commitModelSettings(a, {}, true, fail) == fail());
    VERIFY(hasModelCredential(a));
    bool committed = false;
    VERIFY(!commitModelSettings(a, "invalid\nkey", false, [&] { committed = true; return QString{}; }).isEmpty());
    VERIFY(!committed && hasModelCredential(a));
    VERIFY(clearModelCredential(b).isEmpty() && hasModelCredential(a));
    VERIFY(clearModelCredential(a).isEmpty() && !hasModelCredential(a));
    return true;
}

static bool tools()
{
    ModelRequest request;
    request.messages.append({"user", "Summarize a material"});
    request.materialIds << "m-1";
    VERIFY(runModel(request, {}, {}).toolCalls.isEmpty());
    request.tools.append(QJsonObject{{"type", "function"}, {"function", QJsonObject{{"name", "read_material"}}}});
    const auto result = runModel(request, {}, {});
    VERIFY(result.status == ModelStatus::Completed && result.toolCalls.size() == 1);
    auto call = result.toolCalls.first().toObject();
    auto fn = call["function"].toObject();
    VERIFY(fn["name"] == "read_material");
    VERIFY(QJsonDocument::fromJson(fn["arguments"].toString().toUtf8()).object()["materialId"] == "m-1");
    request.messages.append({"assistant", {}, {}, result.toolCalls});
    request.messages.append({"tool", "evidence", call["id"].toString(), {}});
    const auto answer = runModel(request, {}, {});
    VERIFY(answer.status == ModelStatus::Completed && answer.text.contains("evidence") && answer.toolCalls.isEmpty());
    return true;
}

static bool sse()
{
    QByteArray data = ": keepalive\r\n\r\ndata: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"";
    data += QStringLiteral("材料").toUtf8();
    data += "\"}}]}\r\n\r\n";
    data += R"(data: {"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call1","type":"function","function":{"name":"read_material","arguments":"{\"ma"}}]}}]})";
    data += "\n\n";
    data += R"(data: {"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"terialId\":\"m-1\"}"}}]},"finish_reason":"tool_calls"}]})";
    data += "\n\ndata: [DONE]\n\n";
    QString chunks;
    detail::StreamDecoder decoder([&](const QString& v) { chunks += v; });
    for (char byte : data) VERIFY(decoder.consume(QByteArray(1, byte)));
    auto res = decoder.result();
    VERIFY(decoder.finished() && res.status == ModelStatus::Completed);
    VERIFY(res.text == QStringLiteral("材料") && res.text == chunks && res.toolCalls.size() == 1);
    const auto function = res.toolCalls.first().toObject()["function"].toObject();
    VERIFY(function["arguments"] == QStringLiteral("{\"materialId\":\"m-1\"}"));
    VERIFY(!res.usage);
    const QByteArray body = "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}],\"usage\":null}\n\n";
    const QByteArray usage = "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":13,\"completion_tokens\":4,\"total_tokens\":17}}\n\n";
    const QByteArray end = "data: [DONE]\n\n";
    detail::StreamDecoder counted({});
    VERIFY(counted.consume(body + usage + usage + end));
    VERIFY(counted.result().usage && counted.result().usage->inputTokens == 13 && counted.result().usage->totalTokens == 17);
    for (const auto& badUsage : {QByteArray("-1"), QByteArray("2.5"), QByteArray("null"), QByteArray("\"4\""), QByteArray("3")}) {
        detail::StreamDecoder invalid({});
        auto malformed = usage;
        malformed.replace("\"completion_tokens\":4", "\"completion_tokens\":" + badUsage);
        VERIFY(invalid.consume(body + malformed + end));
        VERIFY(invalid.result().status == ModelStatus::Completed && !invalid.result().usage);
    }
    detail::StreamDecoder cut({});
    VERIFY(cut.consume(body + usage) && !cut.result().usage && cut.result().status == ModelStatus::Failed);
    detail::StreamDecoder truncated({});
    VERIFY(truncated.consume("data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n"));
    VERIFY(truncated.result().status == ModelStatus::Failed);
    detail::StreamDecoder bad({});
    VERIFY(!bad.consume("data: {\"error\":{\"message\":\"PRIVATE\"}}\n\n"));
    VERIFY(!bad.result().error.contains("PRIVATE"));
    detail::StreamDecoder empty({});
    VERIFY(empty.consume("data: [DONE]\n\n") && empty.result().status == ModelStatus::Failed);
    detail::StreamDecoder limited({});
    VERIFY(!limited.consume("data: {\"choices\":[{\"finish_reason\":\"length\",\"delta\":{}}]}\n\n"));
    return true;
}

static bool goalControlSse()
{
    const QByteArray done = "data: [DONE]\n\n";
    const auto event = [](const QByteArray& choice) { return "data: {\"choices\":[" + choice + "]}\n\n"; };
    const auto finalText = event(R"({"delta":{"content":"report","tool_calls":null},"finish_reason":"stop"})");
    detail::StreamDecoder report({}, true);
    VERIFY(report.consume(finalText + done) && report.result().status == ModelStatus::Completed);
    const auto toolStart = event(R"({"delta":{"tool_calls":[{"index":0,"id":"call-A/","type":"function","function":{"name":"propose_goal","arguments":" {\n"}}]}})");
    const auto toolEnd = event(R"({"delta":{"tool_calls":[{"index":0,"id":"01","function":{"name":"_pause","arguments":" } "}}]},"finish_reason":"tool_calls"})");
    detail::StreamDecoder tool({}, true);
    VERIFY(tool.consume(toolStart + toolEnd + done) && tool.result().status == ModelStatus::Completed);
    const auto rawCall = tool.result().toolCalls.first().toObject();
    VERIFY(rawCall.value("id") == "call-A/01" && rawCall.value("function").toObject().value("arguments") == " {\n } ");

    const auto malformed = event(R"({"delta":{"content":"report","tool_calls":{"index":0}},"finish_reason":"stop"})");
    const auto missing = event(R"({"delta":{"content":"report"},"finish_reason":"tool_calls"})");
    const auto badFragment = event(R"({"delta":{"tool_calls":[{"index":0,"id":64}]}})");
    for (const auto& rejected : {malformed, missing, badFragment + toolStart + toolEnd, finalText + toolEnd}) {
        detail::StreamDecoder strict({}, true);
        strict.consume(rejected + done);
        VERIFY(strict.result().status == ModelStatus::Failed && strict.result().toolCalls.isEmpty());
    }
    for (const auto& compatible : {malformed, missing}) {
        detail::StreamDecoder legacy({});
        VERIFY(legacy.consume(compatible + done) && legacy.result().status == ModelStatus::Completed);
    }
    return true;
}

static bool reminderTiming()
{
    constexpr qint64 now = 1910000000000LL;
    constexpr qint64 selected = now + 54321;
    const auto relative = QStringLiteral(R"({"operation":"create","title":"Board meeting","prompt":"Meeting due at 2031-05-12T14:15:16Z","timing":{"kind":"after","seconds":9600}})");
    const auto modelTiming = decodeReminderProposal(relative, now);
    VERIFY(modelTiming && modelTiming->edit.timing && modelTiming->edit.timing->firstAtUtcMs == now + 9600000);
    const auto preferred = decodeReminderProposal(relative, now, selected);
    VERIFY(preferred && preferred->edit.timing && preferred->edit.timing->firstAtUtcMs == selected);
    const auto update = decodeReminderProposal(R"({"operation":"update","target":"R1"})", now, selected);
    VERIFY(update && update->edit.timing && update->edit.timing->firstAtUtcMs == selected);
    VERIFY(!decodeReminderProposal(relative, now, now));
    VERIFY(!decodeReminderProposal(relative, now, maximumReminderInstant + 1));
    VERIFY(!decodeReminderProposal(R"({"operation":"cancel","target":"R1"})", now, selected));
    VERIFY(!decodeReminderProposal(R"({"operation":"update","target":"R1","timing":{"kind":"every","seconds":3600}})", now, selected));
    return true;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    return direct() && permissions() && imagePermissions() && conversationTitles() && credentialScope() &&
        independentCalls() && tools() && sse() && goalControlSse() && reminderTiming() ? 0 : 1;
}
