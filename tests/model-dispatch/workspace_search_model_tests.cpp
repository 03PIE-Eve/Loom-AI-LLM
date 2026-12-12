#include "model_dispatch.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <type_traits>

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

void testWorkspaceSearchSkill()
{
    const WorkspaceSearchScope scope{"group", {"C:/PRIVATE_ROOT", "root-id"}, "allowed"};
    const QString instructions = QStringLiteral("发起一次正文检索。\n依据获准的节录审阅文字。");
    const auto preset = skillPresetId(QString::fromLatin1(workspaceSearchSkillId), "1.0.0", QString(64, 'a'), instructions);
    const WorkspaceSearchSkillActivation activation{"skill-run", preset, instructions, "generation-a"};
    const WorkspaceSearchAction action{activation.runId, "step-1-action-1", "Wire.Skill/1", activation.toolGeneration,
                                       QStringLiteral("  word: \"quoted\"  ")};
    const QJsonArray calls{call(action.wireCallId, workspaceSearchToolName, R"( {"qu\u0065ry":"  word: \"quoted\"  "} )")};
    const ToolDescription literal{workspaceSearchToolName, action.generation, {{"name", workspaceSearchToolName}}};
    const WorkspaceMatches matches{{{"allowed/review.txt", 4, "Found  WORD: \"QUOTED\"  here", QByteArray(64, 'a')}}, 0, false};
    const auto body = workspaceSearchToolBody(matches);
    const QString awaiting = "Preparing the literal search.";
    const QString answer = "Reviewed allowed/review.txt:4.";
    std::atomic_int generations{0}, measurements{0};
    bool current = true;
    auto verifyPrompt = [&](const ModelRequest& request) {
        check((request.messages.size() == 2 || request.messages.size() == 4) &&
              request.messages.first().role == "system" && request.messages.first().content.endsWith("\n\n" + instructions) &&
              request.messages.first().content.count(instructions) == 1 && request.messages.at(1).role == "user" &&
              request.messages.at(1).content == "Review this phrase" && request.approvedEndpoint == defaultVllmEndpoint() &&
              request.materials.isEmpty() && request.materialIds.isEmpty() && !request.image,
              "Workspace search skill changed the approved prompt or included private context");
        if (request.messages.size() == 2) {
            check(request.tools.size() == 1, "Workspace search skill exposed another tool");
            const auto function = request.tools.first().toObject().value("function").toObject();
            check(function.value("name") == workspaceSearchToolName &&
                  function.value("parameters").toObject().value("properties").toObject().keys() == QStringList{"query"},
                  "Workspace search skill changed the literal provider schema");
        } else {
            const auto& assistant = request.messages.at(2);
            const auto& tool = request.messages.at(3);
            check(request.messages.size() == 4 && request.tools.isEmpty() && assistant.role == "assistant" &&
                  assistant.content == awaiting && assistant.toolCalls == calls && tool.role == "tool" &&
                  tool.toolCallId == action.wireCallId && tool.content.toUtf8() == body,
                  "Workspace search skill changed its raw call or approved continuation");
        }
    };
    ModelDispatch model([&](const ModelRequest& request, const Cancelled&, const TextDelta& delta) {
        verifyPrompt(request);
        if (++generations == 1) {
            delta(awaiting);
            return ModelResult{ModelStatus::Completed, {}, awaiting, calls};
        }
        delta(answer);
        return ModelResult{ModelStatus::Completed, {}, answer, {}};
    }, [&](const ModelRequest& request, const Cancelled&) -> std::optional<ModelTokenBudget> {
        verifyPrompt(request);
        ++measurements;
        return ModelTokenBudget{20, 256};
    }, nullptr);
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "local", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"system", "PRIVATE_SYSTEM"}, {"user", "Old prompt"}, {"assistant", "Old answer"}, {"user", "Review this phrase"}};
    baseline.materials = {{"private.txt", "PRIVATE_CONTENT", true}};
    const auto admit = [&](const QString& id) {
        return model.admitWorkspaceSearchSkill(id, preset, action.generation, baseline, scope, {}, [&] { return current; });
    };
    const ModelStep first{action.runId, {}, {literal}, {}};
    auto result = std::make_shared<ModelReply>();
    auto measured = std::make_shared<AgentContextMeasurement>();
    check(admit(action.runId) && !completed(model.generate(first, {}, result)) && !completed(model.measure(first, 0, measured)) &&
          !completed(model.generateWithSkill(action.runId, preset, instructions, {}, {}, std::make_shared<AgentReply>())) &&
          measurements == 0 && generations == 0, "The workspace search skill bypassed mandatory activation");
    auto changed = activation;
    changed.toolGeneration += "-changed";
    check(!completed(model.activate(changed, {})), "Changed generation activated the skill");
    changed = activation;
    changed.presetId = skillPresetId(QString::fromLatin1(workspaceSearchSkillId), "1.0.1", QString(64, 'a'), instructions);
    check(!completed(model.activate(changed, {})), "Changed revision activated the skill");
    changed = activation;
    changed.instructions += '\n';
    check(!completed(model.activate(changed, {})) && completed(model.activate(activation, {})) &&
          !completed(model.activate(activation, {})), "Activation accepted changed instructions, missed its valid call or replayed");
    auto widened = first;
    widened.tools.append(workspaceQueryToolDescription(WorkspaceQueryKind::Glob, "glob-binding"));
    check(!completed(model.generate(widened, {}, result)) && !completed(model.measure(widened, 0, measured)), "Workspace search skill accepted an extra tool");
    widened = first;
    widened.tools.front().generation += "-changed";
    check(!completed(model.generate(widened, {}, result)) && !completed(model.measure(widened, 0, measured)), "Workspace search skill accepted a changed tool generation");
    check(completed(model.measure(first, 0, measured)) && !measured->preparedCall.isEmpty(), "Approved first step could not be measured");
    QString streamed;
    const auto delta = [&](const QString& text) { streamed += text; };
    check(completed(model.generateMeasured(action.runId, measured->preparedCall, {}, delta, result)) && result->toolCalls == calls &&
          streamed.isEmpty(), "First skill step did not yield its raw literal call or streamed an unverified preliminary response");

    const auto reservation = model.prepare(action);
    check(reservation.hasValue() && !model.checkout(action, reservation.value().id).hasValue(), "Workspace search skill bypassed per-query approval");
    const auto& ticket = reservation.value();
    check(model.approveWorkspaceSearch(action.runId, action.actionId, true) && model.checkout(action, ticket.id).hasValue(),
          "Approved workspace search skill could not check out the scope");
    const WorkspaceSearchReceipt receipt{action, ticket.scopeSha256, sha(body)};
    auto forged = matches;
    forged.matches.first().excerpt = "unrelated text";
    check(!model.complete({action, ticket.scopeSha256, sha(workspaceSearchToolBody(forged))}, ticket.id, forged).hasValue() &&
          model.complete(receipt, ticket.id, matches).hasValue(), "Unmatched search excerpts were accepted or exact receipt failed");

    const auto continuation = [&](const QString& content) {
        return QJsonArray{QJsonObject{{"role", "assistant"}, {"content", awaiting}, {"tool_calls", calls}},
                          QJsonObject{{"role", "tool"}, {"tool_call_id", action.wireCallId}, {"content", content}}};
    };
    check(!completed(model.measure({action.runId, continuation(QString::fromUtf8(body) + ' '), {}, {}}, 0, measured)) &&
          !completed(model.measure({action.runId, continuation(QString::fromUtf8(body)), {literal}, {}}, 0, measured)),
          "Workspace search skill measured a forged body or allowed a second literal search");
    check(completed(model.measure({action.runId, continuation(QString::fromUtf8(body)), {}, {}}, 0, measured)) &&
          completed(model.generateMeasured(action.runId, measured->preparedCall, {}, delta, result)) &&
          result->text == answer && streamed == answer && model.workspaceSearchResult(action.runId) &&
          generations == 2 && measurements == 2, "Approved search result did not settle once through the skill");
    current = false;
    check(!model.workspaceSearchResult(action.runId), "Revoked skill scope retained a usable result");

    current = true;
    auto retired = activation;
    retired.runId = "retired-skill";
    plugin_runtime::CancellationSource stop;
    check(admit(retired.runId) && completed(model.activate(retired, stop.token())) &&
          completed(model.measure({retired.runId, {}, {literal}, {}}, 0, measured)) && !measured->preparedCall.isEmpty(),
          "Revocation test could not prepare a measured skill request");
    stop.requestCancel();
    check(!completed(model.generateMeasured(retired.runId, measured->preparedCall, {}, {}, result)) && generations == 2,
          "Cancelled skill activation enabled a previously measured request");
}

void testMalformedWorkspaceSearchSkillResponse()
{
    const WorkspaceSearchScope scope{"group", {"C:/work", "root-id"}, "allowed"};
    const QString instructions = "Inspect the selected phrase.";
    const auto preset = skillPresetId(QString::fromLatin1(workspaceSearchSkillId), "1.0.0", QString(64, 'a'), instructions);
    const ToolDescription literal{workspaceSearchToolName, "generation-a", {{"name", workspaceSearchToolName}}};
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "local", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"user", "Review the selected phrase"}};
    QJsonArray toolCalls;
    ModelDispatch model([&](const ModelRequest&, const Cancelled&, const TextDelta&) -> ModelResult {
        return {ModelStatus::Completed, {}, "Appears to be a report", toolCalls};
    }, nullptr);
    QString runId = "invalid";
    for (const auto& response : {QJsonArray{}, QJsonArray{call("raw", workspaceSearchToolName, R"({"query":"a","qu\u0065ry":"b"})")},
                                 QJsonArray{call("raw", workspaceSearchToolName, R"({"query":"a\nb"})")}}) {
        toolCalls = response;
        runId += 'x';
        auto output = std::make_shared<ModelReply>(ModelReply{"untouched", {}});
        check(model.admitWorkspaceSearchSkill(runId, preset, literal.generation, baseline, scope, {}, [] { return true; }) &&
              completed(model.activate({runId, preset, instructions, literal.generation}, {})) &&
              !completed(model.generate({runId, {}, {literal}, {}}, {}, output)) && output->text == "untouched",
              "Workspace search skill accepted a direct report or malformed literal call");
        model.release(runId);
    }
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

enum class ReadCase { Approved, Declined, Retired, WrongFile, SearchOnly };

void testRead(ReadCase scenario, bool glob = false, bool reuseWireId = false)
{
    const WorkspaceSearchScope scope{"group", {"C:/PRIVATE_ROOT", "root-id"}, "allowed"};
    const WorkspaceSearchAction search{"read-run", "step-1-action-1", "wire-search", "literal-a", "match"};
    const WorkspaceQueryAction paths{search.runId, search.actionId, search.wireCallId, "glob-a", {WorkspaceQueryKind::Glob, "*.txt", {}}};
    const WorkspaceReadAction read{search.runId, "step-2-action-1", reuseWireId ? search.wireCallId : QStringLiteral("wire-read"),
        "read-a", "allowed/note.txt"};
    const auto text = QStringLiteral("earlier line\r\nmatch \u4E2D\U0001F9F5 ") + QStringLiteral("\u4E2D\U0001F9F5").repeated(1300);
    const WorkspaceText file{text.toUtf8(), sha(text.toUtf8())};
    const WorkspaceMatches matches{{{read.relativeFile, 2, "match", file.sha256}}, 0, false};
    const WorkspaceQueryResult discovered{{{read.relativeFile, 1}}, {}, 0, false};
    const WorkspaceReadSelection expected{scope, read.relativeFile, glob ? QByteArray{} : file.sha256, glob ? 1 : 2};
    const auto found = glob ? workspaceQueryToolBody(paths.query.kind, discovered) : workspaceSearchToolBody(matches);
    const auto projected = workspaceReadToolBody(expected, file);
    check(projected.has_value() && projected->size() <= maxWorkspaceToolResultBytes && projected->contains("\xE4\xB8\xAD") &&
          projected->contains("\xF0\x9F\xA7\xB5") && projected->contains("\"truncated\":true") &&
          projected->contains("earlier line") == glob, "UTF-8 read projection did not stay in the approved line range and budget");
    const ToolDescription readTool{workspaceReadToolName, read.generation,
        {{"name", workspaceReadToolName}, {"description", "PRIVATE_PROVIDER_SCHEMA"}}};
    const ToolDescription firstTool = glob ? workspaceQueryToolDescription(paths.query.kind, paths.generation) :
        ToolDescription{workspaceSearchToolName, search.generation, {{"name", workspaceSearchToolName}}};
    const auto readFile = scenario == ReadCase::WrongFile ? QStringLiteral("allowed/other.txt") : read.relativeFile;
    const QJsonArray searchCalls{call(search.wireCallId, firstTool.name, glob ? R"({"pattern":"*.txt"})" : R"({"query":"match"})")};
    const QJsonArray readCalls{call(read.wireCallId, workspaceReadToolName,
        QString::fromUtf8(QJsonDocument(QJsonObject{{"file", readFile}}).toJson(QJsonDocument::Compact)))};
    const auto addExchange = [](QJsonArray& messages, const QJsonArray& calls, const QString& wire, const QByteArray& body) {
        messages.append(QJsonObject{{"role", "assistant"}, {"content", QString{}}, {"tool_calls", calls}});
        messages.append(QJsonObject{{"role", "tool"}, {"tool_call_id", wire}, {"content", QString::fromUtf8(body)}});
    };

    std::atomic_int requests{0};
    ModelDispatch model([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
        const auto step = ++requests;
        check(request.approvedEndpoint == defaultVllmEndpoint() && request.materials.isEmpty() && request.materialIds.isEmpty(),
              "Read widened the endpoint or material scope");
        if (step == 1) {
            check(request.tools.size() == 1 && request.messages.size() == 2, "Read tool leaked into initial search");
            return ModelResult{ModelStatus::Completed, {}, {}, searchCalls};
        }
        if (step == 2) {
            check(request.messages.size() == 4 && request.messages.back().content.toUtf8() == found &&
                  !request.messages.back().content.contains("PRIVATE"), "Read proposal did not use the verified search result");
            if (scenario == ReadCase::SearchOnly) {
                check(request.tools.isEmpty(), "Retired optional read provider was still offered");
                return ModelResult{ModelStatus::Completed, {}, "Search answer", {}};
            }
            check(request.tools.size() == 1 && request.tools.at(0).toObject().value("function").toObject() ==
                  workspaceReadToolDescription(read.generation).function &&
                  !QJsonDocument(request.tools).toJson().contains("PRIVATE"), "The gateway trusted a modified read descriptor");
            return ModelResult{ModelStatus::Completed, {}, {}, readCalls};
        }
        check(step == 3 && request.tools.isEmpty() && request.messages.size() == 6 &&
              request.messages.at(3).content.toUtf8() == found && request.messages.last().toolCallId == read.wireCallId &&
              request.messages.last().content.toUtf8() == *projected, "The final model request changed a verified tool result");
        return ModelResult{ModelStatus::Completed, {}, "Read answer", {}};
    }, nullptr);
    ModelRequest baseline;
    baseline.config = {ModelProvider::Vllm, "local", defaultVllmEndpoint()};
    baseline.approvedEndpoint = baseline.config.endpoint;
    baseline.messages = {{"user", "Find and read the document"}};
    bool available = true;
    auto output = std::make_shared<ModelReply>();
    check(model.admitWorkspaceSearch(search.runId, baseline, scope, {}, [] { return true; },
                                    [] { return true; }, [&] { return available; }) &&
          completed(model.generate({search.runId, {}, {firstTool}, {}}, {}, output)),
          "Search and read run could not start");
    const auto acceptSearch = [&](const auto& action, const auto& results) {
        const auto ticket = model.prepare(action);
        using Action = std::decay_t<decltype(action)>;
        using Receipt = std::conditional_t<std::is_same_v<Action, WorkspaceQueryAction>, WorkspaceQueryReceipt, WorkspaceSearchReceipt>;
        check(ticket.hasValue() && model.approveWorkspaceSearch(action.runId, action.actionId, true) &&
              model.checkout(action, ticket.value().id).hasValue() &&
              model.complete(Receipt{action, ticket.value().scopeSha256, sha(found)}, ticket.value().id, results).hasValue(),
              "Read precondition could not settle an authorized search");
    };
    if (glob) acceptSearch(paths, discovered);
    else acceptSearch(search, matches);
    check(!model.prepare(read).hasValue(), "A search receipt replaced the read model call");

    QJsonArray continuation;
    addExchange(continuation, searchCalls, search.wireCallId, found);
    if (scenario == ReadCase::SearchOnly) available = false;
    const auto second = completed(model.generate({search.runId, continuation, {readTool}, {}}, {}, output));
    check(requests == 2 && second == (scenario != ReadCase::WrongFile), "Read selection escaped the same-run search results");
    if (scenario == ReadCase::WrongFile) {
        check(!model.prepare(read).hasValue(), "An unlisted path created a valid read reservation");
        return;
    }
    if (scenario == ReadCase::SearchOnly) {
        check(model.workspaceSearchResult(search.runId).has_value(), "Search-only answer lost the existing result card");
        return;
    }

    auto wrong = read;
    wrong.relativeFile = "allowed/other.txt";
    check(!model.prepare(wrong).hasValue(), "Different file was reserved");
    wrong = read;
    wrong.wireCallId = "forged-wire-id";
    check(!model.prepare(wrong).hasValue(), "A different raw call id was accepted for a read");
    wrong = read;
    wrong.actionId = search.actionId;
    check(!model.prepare(wrong).hasValue(), "The search action id was reused for a read");
    const auto reservation = model.prepare(read);
    check(reservation.hasValue(), "Verified read request was not reserved");
    const auto ticket = reservation.value();
    const auto label = model.workspaceSearchApprovalLabel(read.runId, read.actionId);
    check(label.contains(read.relativeFile) && label.contains(defaultVllmEndpoint().toString()) &&
          !label.contains("PRIVATE") && ticket.selectionSha256 == workspaceReadSelectionDigest(expected) &&
          !model.prepare(read).hasValue() && !model.checkout(read, ticket.id).hasValue(),
          "Read approval failed to identify file, endpoint or one-use reservation");
    check(!model.approveWorkspaceSearch(read.runId, search.actionId, true), "Old search approval unlocked file read");
    check(model.approveWorkspaceSearch(read.runId, read.actionId, scenario != ReadCase::Declined),
          "Read decision was not applied");
    if (scenario == ReadCase::Declined) {
        check(!model.checkout(read, ticket.id).hasValue() && requests == 2, "Declined file was read");
        return;
    }

    const auto checkout = model.checkout(read, ticket.id);
    check(checkout.hasValue() && checkout.value().expectedSha256 == expected.expectedSha256 &&
          checkout.value().firstLine == expected.firstLine && !model.checkout(read, ticket.id).hasValue(),
          "Read checkout did not fix the discovered file and initial line");
    const WorkspaceReadReceipt receipt{read, ticket.selectionSha256, file.sha256, sha(*projected)};
    if (!glob) {
        const WorkspaceText changed{"different UTF-8 bytes", sha("different UTF-8 bytes")};
        check(!workspaceReadToolBody(checkout.value(), changed).has_value() &&
              !model.complete({read, ticket.selectionSha256, changed.sha256, receipt.resultSha256}, ticket.id, changed).hasValue(),
              "Changed snapshot was allowed for a digest-bound text match");
    }
    auto forged = receipt;
    forged.resultSha256 = sha(*projected + 'x');
    check(!model.complete(forged, ticket.id, file).hasValue() && model.complete(receipt, ticket.id, file).hasValue(),
          "Read receipt was not bound to exact projected content");
    auto modified = continuation;
    addExchange(modified, readCalls, read.wireCallId, *projected + 'x');
    check(!completed(model.generate({read.runId, modified, {}, {}}, {}, output)) && requests == 2,
          "Forged workspace read reached the model");
    addExchange(continuation, readCalls, read.wireCallId, *projected);
    if (scenario == ReadCase::Retired) available = false;
    const auto final = completed(model.generate({read.runId, continuation, {}, {}}, {}, output));
    check(final == (scenario == ReadCase::Approved) && requests == (final ? 3 : 2), "Read retirement or final result validation failed");
    if (final)
        check(glob ? model.workspaceQueryResult(read.runId).has_value() : model.workspaceSearchResult(read.runId).has_value(),
              "Final read answer discarded its original search card");
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        test();
        testWorkspaceSearchSkill();
        testMalformedWorkspaceSearchSkillResponse();
        testPattern({WorkspaceQueryKind::Glob, "**/*.{txt,md}", {}}, QStringLiteral(R"({"pattern":"**/*.{txt,md}"})"),
                    {{{"allowed/note.txt", 1}}, {}, 0, false});
        testPattern({WorkspaceQueryKind::Regex, "word[0-9]+", "**/*.txt"},
                    QStringLiteral(R"({"pattern":"word[0-9]+","include":"**/*.txt"})"),
                    {{}, {{{"allowed/note.txt", 4, "match word12", QByteArray(64, 'a')}, 6, 6}}, 0, false});
        testRead(ReadCase::Approved);
        testRead(ReadCase::Approved, true);
        testRead(ReadCase::Approved, false, true);
        testRead(ReadCase::Declined);
        testRead(ReadCase::Retired);
        testRead(ReadCase::WrongFile);
        testRead(ReadCase::SearchOnly);
        return 0;
    }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
