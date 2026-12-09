#include "model_dispatch.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;

void check(bool condition, const char* failure)
{
    if (!condition) throw std::runtime_error(failure);
}

bool completed(const Task& task)
{
    QElapsedTimer timer;
    timer.start();
    while (!task.isReady() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    check(task.isReady(), "Workspace search model did not settle");
    return task.tryResult()->hasValue();
}

QJsonObject call(const QString& id)
{
    return {{"id", id}, {"type", "function"}, {"function", QJsonObject{
        {"name", workspaceSearchToolName}, {"arguments", QStringLiteral(R"({"query":"word"})")}}}};
}

QByteArray sha(const QByteArray& body)
{
    return QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
}

void test()
{
    const WorkspaceSearchScope scope{"group", {"C:/PRIVATE_ROOT", "root-id"}, "allowed"};
    const WorkspaceSearchAction action{"run", "step-1-action-1", "wire-result", "generation-a", "word"};
    const WorkspaceMatches matches{{{"allowed/note.txt", 4, "match word", QByteArray(64, 'a')}}, 0, false};
    const auto body = workspaceSearchToolBody(matches);
    const ToolDescription tool{workspaceSearchToolName, action.generation,
        {{"name", workspaceSearchToolName}, {"description", "PRIVATE_PROVIDER"}, {"parameters", QJsonObject{{"path", "PRIVATE_PATH"}}}}};
    const QJsonArray calls{call(action.wireCallId)};
    const auto messages = [&](QString wire, QString text) {
        return QJsonArray{QJsonObject{{"role", "assistant"}, {"content", QString{}}, {"tool_calls", calls}},
                          QJsonObject{{"role", "tool"}, {"tool_call_id", wire}, {"content", text}}};
    };
    std::atomic_int requests{0};
    std::atomic_bool multi{false};
    ModelDispatch model([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        ++requests;
        check(request.approvedEndpoint == defaultVllmEndpoint() && request.materials.isEmpty() && request.materialIds.isEmpty(),
              "Material or endpoint escaped the approved scope");
        check(request.messages.at(1).content == "search for word", "Current prompt was changed or previous messages were included");
        if (request.messages.size() == 2) {
            const auto fields = request.tools.first().toObject().value("function").toObject().value("parameters").toObject();
            check(request.tools.size() == 1 && fields.value("properties").toObject().keys() == QStringList{"query"} &&
                  !QJsonDocument(request.tools).toJson().contains("PRIVATE"), "First request received an untrusted descriptor or location");
            return ModelResult{ModelStatus::Completed, {}, {}, multi.load() ? QJsonArray{call(action.wireCallId), call("duplicate-query")} : calls};
        }
        check(request.messages.size() == 4 && request.tools.isEmpty() && request.messages.at(3).toolCallId == action.wireCallId &&
              request.messages.at(3).content.toUtf8() == body, "Continuation changed the exact authorized tool result");
        return ModelResult{ModelStatus::Completed, {}, "See allowed/note.txt:4", {}};
    }, nullptr);
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "local", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"system", "PRIVATE_OTHER_TEXT"}, {"user", "search for word"}};
    baseline.materials = {{"rejected.txt", "PRIVATE_OTHER_CONTENT", true}};
    bool current = true;
    auto output = std::make_shared<ModelReply>();
    check(model.admitWorkspaceSearch(action.runId, baseline, scope, {}, [&] {return current;}), "Approved scope could not admit");
    check(completed(model.generate({action.runId, {}, {tool}, {}}, {}, output)) && output->toolCalls == calls,
          "Search model did not generate the verified tool call");
    auto forgeries = action;
    forgeries.wireCallId = "different-id";
    check(!model.prepare(forgeries).hasValue(), "Original wire id was ignored");
    forgeries = action;
    forgeries.query = "changed-query";
    check(!model.prepare(forgeries).hasValue(), "Unapproved query was reserved");
    const auto reservation = model.prepare(action);
    check(reservation.hasValue(), "Valid search reservation was rejected");
    const auto ticket = reservation.value();
    check(!model.prepare(action).hasValue() && !model.checkout(action, ticket.id).hasValue() &&
          !model.workspaceSearchApprovalLabel(action.runId, action.actionId).isEmpty(), "One-use approval was bypassed");
    check(model.approveWorkspaceSearch(action.runId, action.actionId, true) && model.checkout(action, ticket.id).hasValue() &&
          !model.checkout(action, ticket.id).hasValue(), "Owner approval did not unlock exactly one scope checkout");
    const WorkspaceSearchReceipt receipt{action, ticket.scopeSha256, sha(body)};
    auto otherDirectory = matches;
    otherDirectory.matches[0].relativeFile = "denied/note.txt";
    check(!model.complete({action, ticket.scopeSha256, sha(workspaceSearchToolBody(otherDirectory))}, ticket.id, otherDirectory).hasValue() &&
          !model.complete({action, QByteArray(64, 'f'), sha(body)}, ticket.id, matches).hasValue() &&
          !model.complete({action, ticket.scopeSha256, sha(body + 'x')}, ticket.id, matches).hasValue(), "Invalid scope or result was attested");
    check(model.complete(receipt, ticket.id, matches).hasValue(), "Valid completion receipt was rejected");
    model.discard(action, ticket.id);
    check(!model.workspaceSearchResult(action.runId) &&
          !completed(model.generate({action.runId, messages("wrong-wire", QString::fromUtf8(body)), {}, {}}, {}, output)) &&
          !completed(model.generate({action.runId, messages(action.wireCallId, QString::fromUtf8(body) + 'x'), {}, {}}, {}, output)) &&
          requests == 1, "Wrong continuation reached the model or exposed a result card");
    check(completed(model.generate({action.runId, messages(action.wireCallId, QString::fromUtf8(body)), {}, {}}, {}, output)) &&
          model.workspaceSearchResult(action.runId) && requests == 2, "Verified continuation did not complete");
    current = false;
    check(!model.workspaceSearchResult(action.runId), "Revoked scope still exposed the result");
    current = true;
    multi = true;
    check(model.admitWorkspaceSearch("multi", baseline, scope, {}, [&] {return current;}) &&
          !completed(model.generate({"multi", {}, {tool}, {}}, {}, output)) && requests == 3,
          "Parallel model search calls were accepted");
    check(completed(model.shutdown()), "Model owner did not drain");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { test(); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
