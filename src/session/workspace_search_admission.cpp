#include "workspace_search_admission.hpp"
#include <QDir>
#include <QObject>
#include <QUuid>
#include <algorithm>
#include <limits>
#include <tuple>

namespace loom_ai {
namespace {
namespace pr = plugin_runtime;
using namespace ports;

template<class T> pr::Result<T> rejected()
{
    return pr::Result<T>::failure(pr::makeError(pr::ErrorCode::InvalidArgument, "Workspace search is outside the approved action"));
}

QString issuedQuery(const QJsonObject& call)
{
    const auto function = call.value("function").toObject();
    if (call.value("type") != "function" || call.value("id").toString().isEmpty() ||
        function.value("name") != workspaceSearchToolName) return {};
    const auto args = QJsonDocument::fromJson(function.value("arguments").toString().toUtf8()).object();
    if (args.size() != 1 || !args.value("query").isString()) return {};
    const auto query = args.value("query").toString();
    if (query.trimmed().isEmpty() || query.size() > 160 || query.contains('\r') || query.contains('\n') || query.contains(QChar::Null)) return {};
    return query;
}

struct WireSearch {
    QString id, tool, pattern, include;
};

std::optional<WireSearch> wireSearch(const QJsonObject& call)
{
    const auto id = call.value("id").toString();
    const auto fn = call.value("function").toObject();
    const auto tool = fn.value("name").toString();
    if (id.isEmpty() || call.value("type") != "function") return {};
    if (tool == workspaceSearchToolName) {
        const auto query = issuedQuery(call);
        if (query.isEmpty()) return {};
        return WireSearch{id, tool, query, {}};
    }
    const auto query = workspaceQueryToolArguments(tool, fn.value("arguments").toString());
    if (!query) return {};
    return WireSearch{id, tool, query->pattern, query->include};
}

bool relativePath(const QString& path)
{
    if (path.isEmpty() || path.size() > maxWorkspaceToolResultBytes || path.contains('\\') || path.contains(':')) return false;
    if (std::any_of(path.cbegin(), path.cend(), [](QChar c) { return c.category() == QChar::Other_Control; })) return false;
    for (const auto& part : path.split('/'))
        if (part.isEmpty() || part == "." || part == "..") return false;
    return true;
}

bool digest(const QByteArray& value)
{
    return value.size() == 64 && std::all_of(value.cbegin(), value.cend(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

QByteArray sha(const QByteArray& value)
{
    return QCryptographicHash::hash(value, QCryptographicHash::Sha256).toHex();
}

bool validMatch(const WorkspaceMatch& match, const QString& prefix)
{
    return relativePath(match.relativeFile) && match.relativeFile.startsWith(prefix) && digest(match.sha256) &&
        match.line > 0 && match.line <= std::numeric_limits<int>::max() && match.excerpt.size() <= maxWorkspaceToolResultBytes &&
        !match.excerpt.contains(QChar::Null);
}

QString scopePrefix(const WorkspaceSearchScope& scope)
{
    return scope.relativeDirectory.isEmpty() ? QString{} : scope.relativeDirectory + '/';
}
}

WorkspaceSearchAdmission::WorkspaceSearchAdmission(WorkspaceSearchScope scope, std::function<bool()> current,
                                                   std::function<bool()> patternsCurrent)
    : scope_(std::move(scope)), current_(std::move(current)), patternsCurrent_(std::move(patternsCurrent)) {}

bool WorkspaceSearchAdmission::Action::operator==(const Action& other) const
{
    return std::tie(run, local, wire, tool, generation, pattern, include) ==
           std::tie(other.run, other.local, other.wire, other.tool, other.generation, other.pattern, other.include);
}

WorkspaceSearchAdmission::Action WorkspaceSearchAdmission::Action::from(const WorkspaceSearchAction& action)
{
    return {action.runId, action.actionId, action.wireCallId, workspaceSearchToolName, action.generation, action.query, {}};
}

WorkspaceSearchAdmission::Action WorkspaceSearchAdmission::Action::from(const WorkspaceQueryAction& action)
{
    const auto tool = validWorkspaceQuerySpec(action.query) ? workspaceQueryToolName(action.query.kind) : QString{};
    return {action.runId, action.actionId, action.wireCallId, tool, action.generation, action.query.pattern, action.query.include};
}

bool WorkspaceSearchAdmission::validScope(const WorkspaceSearchScope& scope)
{
    return !scope.workspaceId.isEmpty() && QDir::isAbsolutePath(scope.root.path) && !scope.root.identity.isEmpty() &&
        (scope.relativeDirectory.isEmpty() || relativePath(scope.relativeDirectory));
}

bool WorkspaceSearchAdmission::patternsAvailable() const { return patternsCurrent_ && patternsCurrent_(); }

bool WorkspaceSearchAdmission::current() const
{
    return current_ && current_() && (action_.tool.isEmpty() || action_.tool == workspaceSearchToolName || patternsAvailable());
}

bool WorkspaceSearchAdmission::beginModelCall(const QVector<ToolDescription>& tools, bool followup)
{
    if (!current()) return false;
    if (followup) {
        if (!tools.isEmpty() || stage_ != Stage::Receipted) return false;
        stage_ = Stage::FollowingUp;
        return true;
    }
    if (!generations_.isEmpty() || tools.isEmpty() || tools.size() > 3) return false;
    QHash<QString, QString> generations;
    for (const auto& tool : tools) {
        const bool pattern = tool.name == workspaceGlobToolName || tool.name == workspaceRegexToolName;
        if ((tool.name != workspaceSearchToolName && (!pattern || !patternsAvailable())) ||
            tool.generation.isEmpty() || tool.function.value("name") != tool.name || generations.contains(tool.name)) return false;
        generations.insert(tool.name, tool.generation);
    }
    generations_ = std::move(generations);
    return true;
}

void WorkspaceSearchAdmission::finishModelCall()
{
    if (stage_ == Stage::FollowingUp) stage_ = Stage::Replied;
}

bool WorkspaceSearchAdmission::validResponse(const QJsonArray& calls) const
{
    if (calls.isEmpty()) return true;
    if (calls.size() != 1 || stage_ != Stage::Offered) return false;
    const auto query = wireSearch(calls.first().toObject());
    return query && generations_.contains(query->tool) && (query->tool == workspaceSearchToolName || patternsAvailable());
}

bool WorkspaceSearchAdmission::verifyContinuation(const QString& tool, const QString& wireId, const QString& body) const
{
    return current() && stage_ == Stage::Receipted && tool == action_.tool && wireId == action_.wire &&
        body.size() <= maxWorkspaceToolResultBytes && sha(body.toUtf8()) == resultDigest_;
}

std::optional<WorkspaceSearchResult> WorkspaceSearchAdmission::result() const
{
    const auto matches = std::get_if<WorkspaceMatches>(&matches_);
    if (!current() || stage_ != Stage::Replied || !matches) return {};
    return WorkspaceSearchResult{{action_.run, action_.local, action_.wire, action_.generation, action_.pattern}, scope_, *matches};
}

std::optional<WorkspaceQuerySearchResult> WorkspaceSearchAdmission::queryResult() const
{
    const auto matches = std::get_if<WorkspaceQueryResult>(&matches_);
    if (!current() || stage_ != Stage::Replied || !matches) return {};
    const auto kind = action_.tool == workspaceGlobToolName ? WorkspaceQueryKind::Glob : WorkspaceQueryKind::Regex;
    return WorkspaceQuerySearchResult{{action_.run, action_.local, action_.wire, action_.generation,
                                       {kind, action_.pattern, action_.include}}, scope_, *matches};
}

pr::Result<WorkspaceSearchTicket> WorkspaceSearchAdmission::prepare(const WorkspaceSearchAction& action, const QJsonArray& modelCalls)
{
    return prepare(Action::from(action), modelCalls);
}

pr::Result<WorkspaceSearchTicket> WorkspaceSearchAdmission::prepare(const WorkspaceQueryAction& action, const QJsonArray& modelCalls)
{
    return prepare(Action::from(action), modelCalls);
}

pr::Result<WorkspaceSearchTicket> WorkspaceSearchAdmission::prepare(Action action, const QJsonArray& calls)
{
    if (!current() || stage_ != Stage::Offered || action.local.isEmpty() || action.generation.isEmpty() ||
        generations_.value(action.tool) != action.generation || calls.size() != 1) return rejected<WorkspaceSearchTicket>();
    const auto query = wireSearch(calls.first().toObject());
    if (!query || query->id != action.wire || query->tool != action.tool || query->pattern != action.pattern ||
        query->include != action.include || (action.tool != workspaceSearchToolName && !patternsAvailable()))
        return rejected<WorkspaceSearchTicket>();
    action_ = std::move(action);
    stage_ = Stage::Prepared;
    ticket_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return pr::Result<WorkspaceSearchTicket>::success({ticket_, workspaceSearchScopeDigest(scope_)});
}

bool WorkspaceSearchAdmission::matches(const Action& action, const QString& ticket) const
{
    return !ticket_.isEmpty() && ticket == ticket_ && action == action_;
}

bool WorkspaceSearchAdmission::revocable() const
{
    return stage_ == Stage::Prepared || stage_ == Stage::Approved || stage_ == Stage::CheckedOut;
}

bool WorkspaceSearchAdmission::approve(const QString& actionId, bool allow)
{
    if (!current() || ticket_.isEmpty() || actionId != action_.local) return false;
    if (allow && stage_ == Stage::Prepared) { stage_ = Stage::Approved; return true; }
    if (!allow && revocable()) { stage_ = Stage::Revoked; return true; }
    return false;
}

QString WorkspaceSearchAdmission::approvalLabel(const QString& actionId, const QString& model, const QString& endpoint) const
{
    if (!current() || stage_ != Stage::Prepared || actionId != action_.local) return {};
    const auto directory = scope_.relativeDirectory.isEmpty() ? QObject::tr("工作区根目录") : scope_.relativeDirectory;
    if (action_.tool == workspaceSearchToolName)
        return QObject::tr("目录：%1\n查询：%2\n模型：%3\n端点：%4\n将有界的匹配节录发送给此模型。")
            .arg(directory, action_.pattern, model, endpoint);
    const bool glob = action_.tool == workspaceGlobToolName;
    const auto pattern = glob ? QObject::tr("路径通配：%1").arg(action_.pattern) : QObject::tr("正文正则：%1").arg(action_.pattern);
    const auto filter = action_.include.isEmpty() ? QString{} : QObject::tr("\n路径筛选：%1").arg(action_.include);
    const auto output = glob ? QObject::tr("将有界的相对文件路径发送给此模型。") : QObject::tr("将有界的匹配节录发送给此模型。");
    return QObject::tr("目录：%1\n%2%3\n模型：%4\n端点：%5\n%6").arg(directory, pattern, filter, model, endpoint, output);
}

pr::Result<WorkspaceSearchScope> WorkspaceSearchAdmission::checkout(const WorkspaceSearchAction& action, const QString& ticket)
{
    return checkout(Action::from(action), ticket);
}

pr::Result<WorkspaceSearchScope> WorkspaceSearchAdmission::checkout(const WorkspaceQueryAction& action, const QString& ticket)
{
    return checkout(Action::from(action), ticket);
}

pr::Result<WorkspaceSearchScope> WorkspaceSearchAdmission::checkout(const Action& action, const QString& ticket)
{
    if (!current() || stage_ != Stage::Approved || !matches(action, ticket)) return rejected<WorkspaceSearchScope>();
    stage_ = Stage::CheckedOut;
    return pr::Result<WorkspaceSearchScope>::success(scope_);
}

pr::Result<void> WorkspaceSearchAdmission::complete(const WorkspaceSearchReceipt& receipt, const QString& ticket,
                                                      const WorkspaceMatches& result)
{
    if (!receiptMatches(Action::from(receipt.action), ticket, receipt.scopeSha256) ||
        result.matches.size() > maxWorkspaceToolMatches || result.skippedFiles < 0) return rejected<void>();
    const auto prefix = scopePrefix(scope_);
    for (const auto& match : result.matches) if (!validMatch(match, prefix)) return rejected<void>();
    if (!acceptBody(workspaceSearchToolBody(result), receipt.resultSha256)) return rejected<void>();
    matches_ = result;
    return pr::Result<void>::success();
}

pr::Result<void> WorkspaceSearchAdmission::complete(const WorkspaceQueryReceipt& receipt, const QString& ticket,
                                                      const WorkspaceQueryResult& result)
{
    if (!receiptMatches(Action::from(receipt.action), ticket, receipt.scopeSha256) || result.skippedFiles < 0)
        return rejected<void>();
    const auto prefix = scopePrefix(scope_);
    if (receipt.action.query.kind == WorkspaceQueryKind::Glob) {
        if (!result.matches.isEmpty() || result.paths.size() > maxWorkspaceToolMatches) return rejected<void>();
        for (const auto& hit : result.paths)
            if (!relativePath(hit.relativeFile) || !hit.relativeFile.startsWith(prefix)) return rejected<void>();
    } else {
        if (!result.paths.isEmpty() || result.matches.size() > maxWorkspaceToolMatches) return rejected<void>();
        for (const auto& hit : result.matches)
            if (!validMatch(hit.match, prefix) || hit.column < 0 || hit.length < 0 ||
                hit.column > std::numeric_limits<int>::max() - hit.length) return rejected<void>();
    }
    if (!acceptBody(workspaceQueryToolBody(receipt.action.query.kind, result), receipt.resultSha256)) return rejected<void>();
    matches_ = result;
    return pr::Result<void>::success();
}

bool WorkspaceSearchAdmission::receiptMatches(const Action& action, const QString& ticket, const QByteArray& scope) const
{
    return current() && stage_ == Stage::CheckedOut && matches(action, ticket) && scope == workspaceSearchScopeDigest(scope_);
}

bool WorkspaceSearchAdmission::acceptBody(const QByteArray& body, const QByteArray& expected)
{
    if (body.size() > maxWorkspaceToolResultBytes || sha(body) != expected) return false;
    resultDigest_ = expected;
    stage_ = Stage::Receipted;
    return true;
}

void WorkspaceSearchAdmission::discard(const WorkspaceSearchAction& action, const QString& ticket)
{
    discard(Action::from(action), ticket);
}

void WorkspaceSearchAdmission::discard(const WorkspaceQueryAction& action, const QString& ticket)
{
    discard(Action::from(action), ticket);
}

void WorkspaceSearchAdmission::discard(const Action& action, const QString& ticket)
{
    if (revocable() && matches(action, ticket)) stage_ = Stage::Revoked;
}

} // namespace loom_ai
