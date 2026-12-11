#include "model_dispatch.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;

void check(bool condition, const char* reason)
{
    if (!condition) throw std::runtime_error(reason);
}

bool completed(const Task& task)
{
    QElapsedTimer timer;
    timer.start();
    while (!task.isReady() && timer.elapsed() < 65000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    check(task.isReady(), "Goal model task did not settle");
    return task.tryResult()->hasValue();
}

void test(bool live)
{
    const ModelConfig config{ModelProvider::Vllm, qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"),
        QUrl(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()))};
    const GoalRoundId round{"run", "goal", 2, 4};
    const QString objective = "Repeat the code word from the immediately preceding report, then complete the objective.";
    const QStringList prior = live ? QStringList{"The code word is SILVER."} :
        QStringList{QString(512, 'x'), QString(8192, 'y'), QString(8192, 'z')};
    std::atomic_int calls{0};
    std::atomic_bool invalid{false};
    ModelDispatch model([&](const ModelRequest& request, const Cancelled& cancel, const TextDelta& delta) {
        ++calls;
        check(request.config.model == config.model && request.approvedEndpoint == config.endpoint &&
              request.config.endpoint == config.endpoint, "Model destination differed from goal admission");
        check(request.output == ModelOutput::GoalRound && request.messages.size() == 2 &&
              request.messages.first().role == "system" && request.messages.last().role == "user" &&
              request.tools.isEmpty() && request.materials.isEmpty() && request.materialIds.isEmpty(),
              "Goal request included data or tools outside its admission");
        const auto input = QJsonDocument::fromJson(request.messages.last().content.toUtf8()).object();
        const auto reports = input.value("previous_reports").toArray();
        check(input.size() == 3 && input.value("objective") == objective && input.value("round").toInt() == round.number &&
              reports.size() == (live ? 1 : 2) && reports.first().toString() == prior.at(live ? 0 : 1) &&
              reports.last().toString() == prior.last(), "Goal request mixed revisions or lost the most recent reports");
        if (live) return runModel(request, cancel, delta);
        const auto text = invalid ? QStringLiteral(R"({"report":"forged","disposition":"invented"})") :
                                    QStringLiteral(R"({"report":"SILVER","disposition":"complete"})");
        return ModelResult{ModelStatus::Completed, {}, text, {}, TokenCounts{30, 8, 38}};
    }, nullptr);
    const auto output = std::make_shared<GoalRoundReply>();
    pr::CancellationSource stop;
    check(model.admitGoal(round, config, objective, prior, stop.token()), "Valid goal did not admit");
    check(!model.admitGoal(round, config, objective, prior, {}), "Goal admission allowed duplicate RunId");
    auto foreign = round;
    ++foreign.revision;
    check(!completed(model.evaluate(foreign, {}, output)) &&
          !completed(model.generate({round.runId}, {}, std::make_shared<ModelReply>())) && calls == 0,
          "Mismatched or legacy port bypassed goal admission");
    check(completed(model.evaluate(round, {}, output)) && output->report.contains("SILVER", Qt::CaseInsensitive) &&
          output->disposition == GoalDisposition::Complete && model.matchesGoalReply(round, *output),
          "Valid structured report did not settle");
    check(!model.matchesGoalReply(foreign, *output) &&
          !model.matchesGoalReply(round, {output->report, GoalDisposition::Continue}) &&
          !completed(model.evaluate(round, {}, output)) && calls == 1 && model.usage(round.runId).completedCalls == 1,
          "Verdict was reusable, unbound to admission, or not counted");
    model.release(round.runId);
    check(!model.matchesGoalReply(round, *output), "Released goal left a committable report");
    if (!live) {
        invalid = true;
        auto next = round;
        next.runId = "invalid";
        check(model.admitGoal(next, config, objective, prior, {}) &&
              !completed(model.evaluate(next, {}, output)) && !model.matchesGoalReply(next, *output),
              "Unexpected model disposition was accepted");
        auto wrong = config;
        wrong.endpoint = QUrl("http://remote.invalid/v1/chat/completions");
        next.runId = "nonlocal";
        check(!model.admitGoal(next, wrong, objective, prior, {}), "Nonlocal goal endpoint approved");
        stop.requestCancel();
        check(!model.admitGoal(next, config, objective, prior, stop.token()) && calls == 2,
              "Cancelled owner admitted model work");
    }
    check(completed(model.shutdown()), "Goal model owner did not drain");
}

QJsonObject tool(const QString& id, const QString& name, const QString& arguments = "{}")
{
    return {{"id", id}, {"type", "function"}, {"function", QJsonObject{{"name", name}, {"arguments", arguments}}}};
}

QStringList offeredTools(const ModelRequest& request)
{
    QStringList names;
    for (const auto& value : request.tools) {
        const auto definition = value.toObject().value("function").toObject();
        const auto parameters = definition.value("parameters").toObject();
        const auto name = definition.value("name").toString();
        check(parameters.value("type") == "object" && parameters.value("properties").isObject() &&
              parameters.value("additionalProperties") == false, "Goal tool accepted undeclared arguments");
        if (name == workspaceSearchToolName) {
            check(parameters.value("properties") == QJsonObject{{"query", QJsonObject{{"type", "string"}}}} &&
                  parameters.value("required") == QJsonArray{"query"}, "Goal search schema exposed fields outside the query");
        } else {
            check(parameters.value("properties").toObject().isEmpty(), "Goal control tool schema allowed arguments");
        }
        names.append(name);
    }
    return names;
}

QJsonObject verifyToolTurn(const ModelRequest& request, int index, const QJsonObject& original, const QString& originalText)
{
    const auto& assistant = request.messages.at(index);
    const auto& result = request.messages.at(index + 1);
    check(assistant.role == "assistant" && assistant.content == originalText && assistant.toolCalls == QJsonArray{original} &&
          result.role == "tool" && result.toolCallId == original.value("id").toString(),
          "Goal continuation changed the original provider turn or call ID");
    return QJsonDocument::fromJson(result.content.toUtf8()).object();
}

void testGoalControl()
{
    const ModelConfig config{ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    const GoalControlScope scope{"history-1", "conversation-1", "workspace-1", "attempt-1", {"control-run", "goal-1", 2, 2}};
    const GoalControlSnapshot snapshot{"Read the current goal and pause after reporting.", 4};
    const QStringList prior{"First report"};
    const auto rawRead = tool("Call.Read-Full.001", getCurrentGoalToolName, " {\n\t } ");
    const auto rawPause = tool("Call.Pause-Full.021", proposeGoalPauseToolName);
    const QString readText = "Reading the admitted goal.";
    const QString pauseText = "Requesting a pause.";
    const GoalRoundReply expectedReply{"Verified progress.", GoalDisposition::Continue};
    std::atomic_int calls{0};
    ModelDispatch model([&](const ModelRequest& request, const Cancelled&, const TextDelta&) -> ModelResult {
        const auto stage = ++calls;
        check(request.config.model == config.model && request.config.endpoint == config.endpoint &&
              request.approvedEndpoint == config.endpoint && request.output == ModelOutput::GoalControl &&
              request.messages.size() == 2 * stage && request.materials.isEmpty() && request.materialIds.isEmpty() &&
              !request.image && request.messages.at(0).role == "system" && request.messages.at(1).role == "user",
              "Goal control did not keep the admitted destination or collected extra context");
        const auto goal = QJsonDocument::fromJson(request.messages.at(1).content.toUtf8()).object();
        check(goal == QJsonObject{{"objective", snapshot.objective}, {"round", scope.round.number},
                                  {"previous_reports", QJsonArray{prior.first()}}}, "Goal prompt changed across steps");
        const auto offered = offeredTools(request);
        if (stage == 1) {
            check(offered == QStringList{getCurrentGoalToolName, proposeGoalPauseToolName}, "Initial goal offers changed");
            return {ModelStatus::Completed, {}, readText, {rawRead}, TokenCounts{25, 5, 30}};
        }
        check(verifyToolTurn(request, 2, rawRead, readText) ==
                  QJsonObject{{"objective", snapshot.objective}, {"round_limit", snapshot.roundLimit},
                              {"round", scope.round.number}, {"status", "running"}}, "Read payload leaked scope or changed values");
        if (stage == 2) {
            check(offered == QStringList{proposeGoalPauseToolName}, "Read remained available in the second step");
            return {ModelStatus::Completed, {}, pauseText, {rawPause}, TokenCounts{32, 6, 38}};
        }
        check(stage == 3 && offered.isEmpty() && verifyToolTurn(request, 4, rawPause, pauseText) ==
                  QJsonObject{{"status", "proposed"}}, "Accepted pause left tools or exposed owner data");
        return {ModelStatus::Completed, {}, R"({"report":"Verified progress.","disposition":"continue"})", {},
                TokenCounts{42, 7, 49}};
    }, nullptr);

    const auto output = std::make_shared<GoalControlStepReply>(GoalRoundReply{"untouched", GoalDisposition::Blocked});
    check(model.admitGoalControl(scope, config, snapshot, prior, {}) &&
          !model.admitGoalControl(scope, config, snapshot, prior, {}), "Goal control freeze was missing or replaceable");
    const GoalControlStep first{scope, 1, {}};
    auto foreign = first;
    foreign.scope.attemptId += "-other";
    check(!completed(model.generateGoalControl(foreign, {}, output)) &&
          !completed(model.generate({scope.round.runId}, {}, std::make_shared<ModelReply>())) &&
          !completed(model.evaluate(scope.round, {}, std::make_shared<GoalRoundReply>())) && calls == 0,
          "A mismatched attempt or legacy model port dispatched a control step");
    const auto firstTask = model.generateGoalControl(first, {}, output);
    check(!completed(model.generateGoalControl(first, {}, output)) && completed(firstTask), "First control step could replay");
    const auto read = std::get<GoalControlCall>(*output);
    check(read.modelCallId == rawRead.value("id").toString() && read.action == GoalControlAction::ReadCurrent,
          "The gateway changed the read provider ID or action");
    GoalControlReceipt readReceipt;
    auto wrong = read;
    wrong.modelCallId.chop(1);
    check(!model.resolveGoalControl(wrong, snapshot, {}, readReceipt) && readReceipt.call.modelCallId.isEmpty() &&
          !model.resolveGoalControl(read, {snapshot.objective, snapshot.roundLimit + 1}, {}, readReceipt) &&
          !completed(model.generateGoalControl({scope, 2, GoalControlReceipt{read, snapshot}}, {}, output)) && calls == 1,
          "An invented or truncated call, changed limit, or unresolved read was accepted");
    check(model.resolveGoalControl(read, snapshot, {}, readReceipt) && !model.resolveGoalControl(read, snapshot, {}, readReceipt),
          "Issued read was unavailable or executable twice");
    auto tampered = readReceipt;
    tampered.snapshot->objective += " altered";
    check(!completed(model.generateGoalControl({scope, 2, tampered}, {}, output)) &&
          completed(model.generateGoalControl({scope, 2, readReceipt}, {}, output)), "Forged or valid read receipt handled incorrectly");
    const auto pause = std::get<GoalControlCall>(*output);
    GoalControlReceipt pauseReceipt;
    check(pause.modelCallId == rawPause.value("id").toString() && pause.action == GoalControlAction::ProposePause &&
          model.resolveGoalControl(pause, snapshot, {}, pauseReceipt) && !pauseReceipt.snapshot &&
          !model.matchesGoalControlReply(scope, {expectedReply, pause}), "A pause proposal was final before the verified report");
    check(completed(model.generateGoalControl({scope, 3, pauseReceipt}, {}, output)), "Goal control final report failed");
    const auto report = std::get<GoalRoundReply>(*output);
    const auto usage = model.usage(scope.round.runId);
    check(model.matchesGoalControlReply(scope, {report, pause}) && !model.matchesGoalControlReply(scope, {report, {}}) &&
          !model.matchesGoalControlReply(scope, {expectedReply, wrong}) &&
          !model.matchesGoalControlReply(foreign.scope, {report, pause}) &&
          !model.matchesGoalControlReply(scope, {{"Clearly altered", report.disposition}, pause}) &&
          !completed(model.generateGoalControl({scope, 3, pauseReceipt}, {}, output)) && calls == 3 &&
          usage.completedCalls == 3 && usage.reportedCalls == 3 && usage.totalTokens == 117,
          "Final result omitted or rewrote its proposal, was reusable, or did not aggregate model usage");
    model.release(scope.round.runId);
    check(!model.matchesGoalControlReply(scope, {report, pause}), "Released goal retained a final report");
}

void testRejectedGoalControl()
{
    const ModelConfig config{ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    GoalControlScope scope{"history", "conversation", {}, "attempt", {"run", "goal", 1, 1}};
    const GoalControlSnapshot snapshot{"An objective", 2};
    const GoalRoundReply final{"A complete report", GoalDisposition::Complete};
    const auto read = tool("provider-1", getCurrentGoalToolName);
    const auto pause = tool("provider-1", proposeGoalPauseToolName);
    auto wrongType = read;
    wrongType.insert("type", "extension");
    const QVector<QJsonArray> invalid{
        {read, tool("provider-2", proposeGoalPauseToolName)}, {wrongType}, {tool({}, getCurrentGoalToolName)},
        {tool("provider-1", getCurrentGoalToolName, R"({"objective":"other"})")},
        {tool("provider-1", getCurrentGoalToolName, QString(QChar(0xfeff)) + "{}")},
        {tool("provider-1", "read_workspace")}, {tool("provider-1", getCurrentGoalToolName, "{ ")}};
    QJsonArray response;
    std::atomic_bool cancelLate{false}, insideWorker{false};
    ModelDispatch model([&](const ModelRequest&, const Cancelled& cancelled, const TextDelta&) -> ModelResult {
        if (cancelLate) {
            insideWorker = true;
            while (!cancelled()) QThread::msleep(1);
        }
        return {ModelStatus::Completed, {}, R"({"report":"A complete report","disposition":"complete"})", response};
    }, nullptr);
    const auto output = std::make_shared<GoalControlStepReply>(GoalRoundReply{"untouched", GoalDisposition::Blocked});
    auto unchanged = [&] { return std::get<GoalRoundReply>(*output).report == "untouched"; };
    for (const auto& invalidCalls : invalid) {
        response = invalidCalls;
        scope.round.runId += "a";
        check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
              !completed(model.generateGoalControl({scope, 1, {}}, {}, output)) && unchanged() &&
              !completed(model.generateGoalControl({scope, 1, {}}, {}, output)) &&
              !model.matchesGoalControlReply(scope, {final, {}}), "Invalid response published or retried a control step");
    }
    scope.round.runId = "read-then-replay-id";
    response = {read};
    check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
          completed(model.generateGoalControl({scope, 1, {}}, {}, output)), "Test read was not accepted");
    GoalControlReceipt receipt;
    check(model.resolveGoalControl(std::get<GoalControlCall>(*output), snapshot, {}, receipt), "Canonical test read failed");
    response = {pause};
    *output = GoalRoundReply{"untouched", GoalDisposition::Blocked};
    check(!completed(model.generateGoalControl({scope, 2, receipt}, {}, output)) && unchanged(),
          "A second tool reused the earlier provider call ID");

    scope.round.runId = "pause-first";
    check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
          completed(model.generateGoalControl({scope, 1, {}}, {}, output)), "Goal could not propose pause first");
    const auto proposed = std::get<GoalControlCall>(*output);
    check(model.resolveGoalControl(proposed, snapshot, {}, receipt), "First-step pause could not resolve");
    *output = GoalRoundReply{"untouched", GoalDisposition::Blocked};
    check(!completed(model.generateGoalControl({scope, 2, receipt}, {}, output)) && unchanged() &&
          !model.matchesGoalControlReply(scope, {final, proposed}), "Tools remained callable after accepted pause");

    scope.round.runId = "direct-final";
    response = {};
    check(model.admitGoalControl(scope, config, snapshot, {}, {}) &&
          completed(model.generateGoalControl({scope, 1, {}}, {}, output)) &&
          model.matchesGoalControlReply(scope, {final, {}}), "Control round could not report directly with tools available");
    auto invented = proposed;
    invented.scope = scope;
    check(!model.matchesGoalControlReply(scope, {final, invented}), "A pause was added to a tool-free result");

    scope.round.runId = "cancel-late";
    cancelLate = true;
    response = {pause};
    *output = GoalRoundReply{"untouched", GoalDisposition::Blocked};
    check(model.admitGoalControl(scope, config, snapshot, {}, {}), "Cancellation fixture failed to admit");
    const auto task = model.generateGoalControl({scope, 1, {}}, {}, output);
    QElapsedTimer timer;
    timer.start();
    while (!insideWorker && timer.elapsed() < 1000) QThread::msleep(1);
    model.release(scope.round.runId);
    check(insideWorker && !completed(task) && unchanged() &&
          !model.resolveGoalControl({scope, 1, "provider-1", GoalControlAction::ProposePause}, snapshot, {}, receipt) &&
          !model.matchesGoalControlReply(scope, {final, {}}), "Retired run published a late valid tool proposal");
    check(completed(model.shutdown()), "Goal control shutdown did not drain");
}

void testGoalWorkspaceSearch()
{
    const ModelConfig config{ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    const GoalControlScope scope{"history", "conversation", "workspace", "attempt", {"search-run", "goal", 1, 1}};
    const WorkspaceSearchScope directory{scope.workspaceId, {QDir::rootPath() + "goal-root", "root-identity"}, "allowed"};
    const GoalWorkspaceSearchRequest request{scope, "harness-binding", workspaceSearchScopeDigest(directory)};
    const GoalControlSnapshot snapshot{"Search for the listed phrase within the approved reports.", 3};
    const auto rawQuery = tool("Provider.Search/010", workspaceSearchToolName, R"( { "qu\u0065ry" : "  needle: \"quoted\"  " } )");
    const auto rawPause = tool("Provider.Pause/022", proposeGoalPauseToolName);
    const WorkspaceMatches matches{{{"allowed/hit.txt", 2, "Found  NEEDLE: \"QUOTED\"  here", QByteArray(64, 'b')}}, 0, false};
    const auto body = workspaceSearchToolBody(matches);
    const auto hash = QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
    const QString searchText = "Preparing the approved search.";
    std::atomic_int calls{0};
    std::atomic_bool current{true};
    ModelDispatch model([&](const ModelRequest& wire, const Cancelled&, const TextDelta&) -> ModelResult {
        const int stage = ++calls;
        check(wire.output == ModelOutput::GoalControl && wire.config.model == config.model && wire.approvedEndpoint == config.endpoint &&
              wire.materialIds.isEmpty() && wire.materials.isEmpty() && !wire.image && wire.messages.size() == stage * 2,
              "Goal workspace search changed its approved input, destination or context");
        check(QJsonDocument::fromJson(wire.messages.at(1).content.toUtf8()).object() ==
              QJsonObject{{"objective", snapshot.objective}, {"round", scope.round.number}, {"previous_reports", QJsonArray{}}},
              "Goal workspace selection or execution identity leaked into model messages");
        const auto offers = offeredTools(wire);
        if (stage == 1) {
            check(offers == QStringList{getCurrentGoalToolName, workspaceSearchToolName, proposeGoalPauseToolName}, "Initial goal search offers differed");
            return {ModelStatus::Completed, {}, searchText, {rawQuery}, TokenCounts{12, 4, 16}};
        }
        check(verifyToolTurn(wire, 2, rawQuery, searchText) == QJsonDocument::fromJson(body).object() &&
              wire.messages.at(3).content.toUtf8() == body, "Goal follow-up changed the exact original call or canonical search payload");
        if (stage == 2) {
            check(offers == QStringList{proposeGoalPauseToolName}, "A second search or read was offered");
            return {ModelStatus::Completed, {}, {}, {rawPause}, TokenCounts{15, 5, 20}};
        }
        check(stage == 3 && offers.isEmpty() && verifyToolTurn(wire, 4, rawPause, {}) == QJsonObject{{"status", "proposed"}},
              "Pause did not close goal workspace tool offers");
        return {ModelStatus::Completed, {}, R"({"report":"Saved search results.","disposition":"continue"})", {}, TokenCounts{18, 6, 24}};
    }, nullptr);
    auto staleRequest = request;
    staleRequest.scopeSha256 = QByteArray(64, 'c');
    const auto allowed = [&] { return current.load(); };
    check(!model.admitGoalWorkspaceSearch(staleRequest, config, snapshot, directory, {}, {}, allowed) &&
          model.admitGoalWorkspaceSearch(request, config, snapshot, directory, {}, {}, allowed), "Wrong directory digest admitted or valid goal search refused");
    const auto reply = std::make_shared<GoalWorkspaceSearchStepReply>();
    check(!completed(model.generateGoalControl({scope, 1, {}}, {}, std::make_shared<GoalControlStepReply>())) &&
          completed(model.generateGoalWorkspaceSearch({scope, 1, {}}, {}, reply)), "Old goal route bypassed workspace search admission");
    const auto action = std::get<GoalWorkspaceSearchCall>(*reply);
    const GoalWorkspaceSearchInvocation invoke{action, "step-1-action-1"};
    const auto expected = goalWorkspaceSearchAction(request, invoke);
    check(expected && action.query == "  needle: \"quoted\"  " && !model.prepare(*expected).hasValue(),
          "Provider query was normalized or a tool proceeded before broker reservation");
    auto altered = invoke;
    altered.call.query = action.query.trimmed();
    check(!model.reserveGoalWorkspaceSearch(altered, snapshot, {}).hasValue(), "Changed query reserved a search");
    check(model.reserveGoalWorkspaceSearch(invoke, snapshot, {}).hasValue() &&
          !model.reserveGoalWorkspaceSearch(invoke, snapshot, {}).hasValue(), "Search reservation missing or replayable");
    auto foreignAction = *expected;
    foreignAction.actionId += "-foreign";
    check(!model.prepare(foreignAction).hasValue(), "A forged Wuwe action consumed the grant");

    const auto prepared = model.prepare(*expected);
    check(prepared.hasValue(), "Exact search did not get a ticket");
    const auto ticket = prepared.value();
    check(!model.checkout(*expected, ticket.id).hasValue() && model.approveWorkspaceSearch(scope.round.runId, invoke.actionId, true) &&
          model.checkout(*expected, ticket.id).hasValue(), "Search checkout was unapproved or unavailable after approval");
    const WorkspaceSearchReceipt rawReceipt{*expected, request.scopeSha256, hash};
    auto wrong = rawReceipt;
    wrong.resultSha256 = QByteArray(64, 'e');
    GoalWorkspaceSearchReceipt receipt;
    check(!model.complete(wrong, ticket.id, matches).hasValue() &&
          !model.settleGoalWorkspaceSearch(invoke, snapshot, {QString::fromUtf8(body), {}}, {}, receipt), "Unmatched Harness receipt was staged or delivered");
    const auto verifyRejected = [&](const WorkspaceMatches& malformed) {
        const auto malformedBody = workspaceSearchToolBody(malformed);
        const WorkspaceSearchReceipt selfConsistent{*expected, request.scopeSha256,
            QCryptographicHash::hash(malformedBody, QCryptographicHash::Sha256).toHex()};
        check(!model.complete(selfConsistent, ticket.id, malformed).hasValue() &&
              !model.settleGoalWorkspaceSearch(invoke, snapshot, {QString::fromUtf8(malformedBody), {}}, {}, receipt) &&
              receipt.invocation.actionId.isEmpty(), "Malformed projection was staged or delivered despite its valid digest");
    };
    auto malformed = matches;
    malformed.matches.first().excerpt = "needle: \"quoted\"";
    verifyRejected(malformed);
    malformed = matches;
    malformed.matches.first().excerpt.append(QChar(ushort(0xd800)));
    verifyRejected(malformed);
    malformed = matches;
    malformed.matches.first().relativeFile.append(QChar(ushort(0xd800)));
    verifyRejected(malformed);
    malformed = matches;
    malformed.matches.first().excerpt += QString(240, 'x');
    verifyRejected(malformed);
    malformed = matches;
    malformed.skippedFiles = 5001;
    verifyRejected(malformed);
    check(model.complete(rawReceipt, ticket.id, matches).hasValue(), "Exact bounded search results were not staged");
    check(!completed(model.generateGoalWorkspaceSearch({scope, 2, GoalWorkspaceSearchReceipt{invoke, rawReceipt}}, {}, reply)) &&
          !model.goalWorkspaceSearchResult(request), "Harness callback alone unlocked the continuation or result card");
    check(!model.settleGoalWorkspaceSearch(invoke, snapshot, {QString::fromUtf8(body) + ' ', {}}, {}, receipt) &&
          !model.settleGoalWorkspaceSearch(invoke, snapshot, {QString::fromUtf8(body), {"unexpected"}}, {}, receipt) &&
          receipt.invocation.actionId.isEmpty(), "A changed result body or unexpected reference published a search");
    pr::CancellationSource stopped;
    stopped.requestCancel();
    check(!model.settleGoalWorkspaceSearch(invoke, snapshot, {QString::fromUtf8(body), {}}, stopped.token(), receipt) &&
          receipt.invocation.actionId.isEmpty(), "Cancelled settlement published a search receipt");
    check(model.settleGoalWorkspaceSearch(invoke, snapshot, {QString::fromUtf8(body), {}}, {}, receipt) &&
          validGoalWorkspaceSearchReceipt(request, invoke, receipt), "A successful Harness delivery could not settle");

    auto forged = receipt;
    forged.receipt.resultSha256 = QByteArray(64, 'e');
    check(!completed(model.generateGoalWorkspaceSearch({scope, 2, forged}, {}, reply)) &&
          completed(model.generateGoalWorkspaceSearch({scope, 2, receipt}, {}, reply)), "A forged digest replaced an accepted search receipt");
    const auto proposed = std::get<GoalControlCall>(*reply);
    GoalControlReceipt pause;
    check(model.resolveGoalControl(proposed, snapshot, {}, pause) && completed(model.generateGoalWorkspaceSearch({scope, 3, pause}, {}, reply)),
          "Search followed by pause did not produce a final report");
    GoalWorkspaceSearchRoundResult result{{std::get<GoalRoundReply>(*reply), proposed}, receipt};
    const auto stored = model.goalWorkspaceSearchResult(request);
    check(stored && stored->receipt.receipt.resultSha256 == hash && workspaceSearchToolBody(stored->matches) == body &&
          model.matchesGoalWorkspaceSearchReply(request, result) && !model.matchesGoalControlReply(scope, result.goal) &&
          !model.matchesGoalWorkspaceSearchReply(request, {result.goal, {}}) &&
          !model.matchesGoalWorkspaceSearchReply(request, {result.goal, forged}) && calls == 3 &&
          model.usage(scope.round.runId).totalTokens == 60, "Final goal result lost the approved search, pause or usage");
    current = false;
    check(!model.goalWorkspaceSearchResult(request) && !model.matchesGoalWorkspaceSearchReply(request, result),
          "Revoked authorization retained a committable search result");
}

void testMalformedGoalSearchQuery()
{
    const ModelConfig config{ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    GoalWorkspaceSearchRequest request{{"history", "conversation", "workspace", "attempt", {"invalid", "goal", 1, 1}}, "gen", {}};
    const WorkspaceSearchScope directory{request.scope.workspaceId, {QDir::rootPath() + "goal-root", "root"}, {}};
    request.scopeSha256 = workspaceSearchScopeDigest(directory);
    QString arguments;
    ModelDispatch model([&](const ModelRequest&, const Cancelled&, const TextDelta&) -> ModelResult {
        return {ModelStatus::Completed, {}, {}, {tool("provider", workspaceSearchToolName, arguments)}};
    }, nullptr);
    for (const auto& raw : {QStringLiteral(R"({"query":"first","query":"second"})"),
                           QStringLiteral(R"({"query":"first","qu\u0065ry":"second"})"),
                           QStringLiteral(R"({"query":"literal","path":"outside"})"),
                           QStringLiteral(R"({"query":"line\nseparator"})")}) {
        arguments = raw;
        request.scope.round.runId += 'x';
        const auto reply = std::make_shared<GoalWorkspaceSearchStepReply>(GoalRoundReply{"untouched", GoalDisposition::Blocked});
        check(model.admitGoalWorkspaceSearch(request, config, {"Goal", 2}, directory, {}, {}, [] { return true; }) &&
              !completed(model.generateGoalWorkspaceSearch({request.scope, 1, {}}, {}, reply)) &&
              std::get<GoalRoundReply>(*reply).report == "untouched", "Malformed or duplicate query fields published a search call");
        model.release(request.scope.round.runId);
    }
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        const bool live = app.arguments().contains("live");
        test(live);
        if (!live) {
            testGoalControl();
            testRejectedGoalControl();
            testGoalWorkspaceSearch();
            testMalformedGoalSearchQuery();
        }
        return 0;
    }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
