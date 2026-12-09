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

QJsonObject call(const QString& id, const QString& name = workspaceSearchToolName,
                 const QString& arguments = QStringLiteral(R"({"query":"word"})"))
{
    return {{"id", id}, {"type", "function"}, {"function", QJsonObject{
        {"name", name}, {"arguments", arguments}}}};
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

void testPattern(WorkspaceQuerySpec query, const QString& rawArguments, WorkspaceQueryResult result)
{
    const auto toolName = workspaceQueryToolName(query.kind);
    const WorkspaceQueryAction action{"query", "step-1-action-1", "wire-pattern", "patterns-a", query};
    const auto body = workspaceQueryToolBody(query.kind, result);
    const QJsonArray calls{call(action.wireCallId, toolName, rawArguments)};
    const QVector<ToolDescription> tools{
        {workspaceSearchToolName, "literal-a", {{"name", workspaceSearchToolName}, {"description", "PRIVATE"}}},
        {workspaceGlobToolName, "patterns-a", {{"name", workspaceGlobToolName}, {"description", "PRIVATE"}}},
        {workspaceRegexToolName, "patterns-a", {{"name", workspaceRegexToolName}, {"description", "PRIVATE"}}}
    };
    const auto continuation = [&](const QJsonArray& toolCalls, const QByteArray& content) {
        return QJsonArray{QJsonObject{{"role", "assistant"}, {"content", QString{}}, {"tool_calls", toolCalls}},
                          QJsonObject{{"role", "tool"}, {"tool_call_id", action.wireCallId},
                                      {"content", QString::fromUtf8(content)}}};
    };
    std::atomic_int requests{0};
    std::atomic_bool duplicates{false};
    QString instructions;
    ModelDispatch model([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        ++requests;
        check(request.messages.at(1).content == "Find the approved pattern" && request.materials.isEmpty() &&
              request.materialIds.isEmpty() && request.approvedEndpoint == defaultVllmEndpoint(),
              "Current query text or endpoint was changed");
        if (request.messages.size() == 2) {
            instructions = request.messages.first().content;
            const auto glob = request.tools.at(1).toObject().value("function").toObject();
            const auto regex = request.tools.at(2).toObject().value("function").toObject();
            check(request.tools.size() == 3 && instructions.contains("at most one advertised workspace tool") &&
                  glob == workspaceQueryToolDescription(WorkspaceQueryKind::Glob, "patterns-a").function &&
                  regex == workspaceQueryToolDescription(WorkspaceQueryKind::Regex, "patterns-a").function &&
                  !QJsonDocument(request.tools).toJson().contains("PRIVATE"),
                  "Query tools did not use the canonical declarations");
            const QJsonArray offered = duplicates
                ? QJsonArray{call(action.wireCallId, toolName, QStringLiteral(R"({"pattern":"a","pattern":"b"})"))}
                : calls;
            return ModelResult{ModelStatus::Completed, {}, {}, offered};
        }
        check(request.messages.size() == 4 && request.messages.first().content == instructions &&
              request.tools.isEmpty() && request.messages.at(3).toolCallId == action.wireCallId &&
              request.messages.at(3).content.toUtf8() == body, "Typed continuation did not preserve the approved bytes");
        return ModelResult{ModelStatus::Completed, {}, "See allowed/note.txt", {}};
    }, nullptr);

    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "local", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"system", "PRIVATE"}, {"user", "Find the approved pattern"}};
    baseline.materials = {{"private.txt", "PRIVATE", true}};
    const WorkspaceSearchScope scope{"group", {"C:/PRIVATE_ROOT", "root-id"}, "allowed"};
    bool providerCurrent = true;
    const auto admit = [&](const QString& id) {
        return model.admitWorkspaceSearch(id, baseline, scope, {}, [] { return true; }, [&] { return providerCurrent; });
    };
    auto output = std::make_shared<ModelReply>();
    check(admit(action.runId) && completed(model.generate({action.runId, {}, tools, {}}, {}, output)) &&
          output->toolCalls == calls, "Typed tool call was not issued");

    auto alteredAction = action;
    alteredAction.query = {query.kind == WorkspaceQueryKind::Glob ? WorkspaceQueryKind::Regex : WorkspaceQueryKind::Glob,
                           query.pattern, {}};
    check(!model.prepare(alteredAction).hasValue(), "Tool kind was ignored");
    alteredAction = action;
    alteredAction.generation = "other";
    check(!model.prepare(alteredAction).hasValue(), "Provider generation was ignored");
    alteredAction = action;
    alteredAction.query.pattern += 'x';
    check(!model.prepare(alteredAction).hasValue(), "Pattern was ignored");
    alteredAction = action;
    alteredAction.query.include += "other";
    check(!model.prepare(alteredAction).hasValue(), "Include filter was ignored");

    const auto reservation = model.prepare(action);
    check(reservation.hasValue(), "Typed search reservation was rejected");
    const auto ticket = reservation.value();
    const auto label = model.workspaceSearchApprovalLabel(action.runId, action.actionId);
    check(label.contains(query.pattern) && label.contains(query.include) && label.contains("allowed") &&
          label.contains(defaultVllmEndpoint().toString()) && !label.contains("PRIVATE") &&
          !model.checkout(action, ticket.id).hasValue(), "Approval lacked the exact query and public scope");
    check(model.approveWorkspaceSearch(action.runId, action.actionId, true) && model.checkout(action, ticket.id).hasValue() &&
          !model.checkout(action, ticket.id).hasValue(), "Typed search checkout was not one-use");
    auto outside = result;
    if (query.kind == WorkspaceQueryKind::Glob) outside.paths.front().relativeFile = "denied/note.txt";
    else outside.matches.front().match.relativeFile = "denied/note.txt";
    const WorkspaceQueryReceipt receipt{action, ticket.scopeSha256, sha(body)};
    check(!model.complete({action, ticket.scopeSha256, sha(workspaceQueryToolBody(query.kind, outside))}, ticket.id, outside).hasValue() &&
          !model.complete({action, ticket.scopeSha256, sha(body + 'x')}, ticket.id, result).hasValue() &&
          !model.complete({action, sha(body), sha(body)}, ticket.id, result).hasValue() &&
          model.complete(receipt, ticket.id, result).hasValue(), "Typed receipt did not enforce scope and exact body");
    check(!model.workspaceQueryResult(action.runId) &&
          !completed(model.generate({action.runId, continuation(calls, body + 'x'), {}, {}}, {}, output)) &&
          requests == 1, "Modified result reached the model");
    const auto finalReply = model.generate({action.runId, continuation(calls, body), {}, {}}, {}, output);
    check(!model.workspaceQueryResult(action.runId), "Search result was exposed before the follow-up reply was committed");
    check(completed(finalReply) && requests == 2 &&
          model.workspaceQueryResult(action.runId) && !model.workspaceSearchResult(action.runId), "Typed result was not exposed after continuation");

    providerCurrent = false;
    check(!model.workspaceQueryResult(action.runId) && admit("unavailable") &&
          !completed(model.generate({"unavailable", {}, tools, {}}, {}, output)) &&
          requests == 2, "Retired pattern provider remained available");
    providerCurrent = true;
    auto pending = action;
    pending.runId = "retire-during-approval";
    check(admit(pending.runId) && completed(model.generate({pending.runId, {}, tools, {}}, {}, output)),
          "Approval candidate could not start");
    const auto pendingTicket = model.prepare(pending);
    check(pendingTicket.hasValue() && model.approveWorkspaceSearch(pending.runId, pending.actionId, true),
          "Approval candidate did not reserve its query");
    providerCurrent = false;
    check(!model.checkout(pending, pendingTicket.value().id).hasValue() && !model.workspaceQueryResult(pending.runId),
          "Retired pattern provider completed an approved query");
    providerCurrent = true;
    duplicates = true;
    check(admit("duplicate") && !completed(model.generate({"duplicate", {}, tools, {}}, {}, output)) && requests == 4,
          "Duplicate JSON keys were accepted for a typed tool");
    check(completed(model.shutdown()), "Pattern model owner did not drain");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        test();
        testPattern({WorkspaceQueryKind::Glob, "**/*.{txt,md}", {}}, QStringLiteral(R"({"pattern":"**/*.{txt,md}"})"),
                    {{{"allowed/note.txt", 1}}, {}, 0, false});
        testPattern({WorkspaceQueryKind::Regex, "word[0-9]+", "**/*.txt"},
                    QStringLiteral(R"({"pattern":"word[0-9]+","include":"**/*.txt"})"),
                    {{}, {{{"allowed/note.txt", 4, "match word12", QByteArray(64, 'a')}, 6, 6}}, 0, false});
        return 0;
    }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
