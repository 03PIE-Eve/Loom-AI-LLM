#include "workspace_search_admission.hpp"
#include <QDir>
#include <QObject>
#include <QUuid>
#include <algorithm>
#include <limits>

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

bool relativePath(const QString& path)
{
    if (path.isEmpty() || path.contains('\\') || path.contains(':')) return false;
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
}

WorkspaceSearchAdmission::WorkspaceSearchAdmission(WorkspaceSearchScope scope, std::function<bool()> current)
    : scope_(std::move(scope)), current_(std::move(current)) {}

bool WorkspaceSearchAdmission::validScope(const WorkspaceSearchScope& scope)
{
    return !scope.workspaceId.isEmpty() && QDir::isAbsolutePath(scope.root.path) && !scope.root.identity.isEmpty() &&
        (scope.relativeDirectory.isEmpty() || relativePath(scope.relativeDirectory));
}

bool WorkspaceSearchAdmission::current() const { return current_ && current_(); }

bool WorkspaceSearchAdmission::beginModelCall(const QVector<ToolDescription>& tools, bool followup)
{
    if (!current()) return false;
    if (followup) {
        if (!tools.isEmpty() || followup_ || stage_ != Stage::Completed) return false;
        followup_ = true;
        return true;
    }
    if (!generation_.isEmpty() || tools.size() != 1) return false;
    const auto& tool = tools.first();
    if (tool.name != workspaceSearchToolName || tool.generation.isEmpty() || tool.function.value("name") != workspaceSearchToolName)
        return false;
    generation_ = tool.generation;
    return true;
}

bool WorkspaceSearchAdmission::validResponse(const QJsonArray& calls)
{
    return calls.isEmpty() || (calls.size() == 1 && !issuedQuery(calls.first().toObject()).isEmpty());
}

bool WorkspaceSearchAdmission::verifyContinuation(const QString& wireId, const QString& body) const
{
    return current() && !followup_ && stage_ == Stage::Completed && wireId == action_.wireCallId &&
        body.size() <= maxWorkspaceToolResultBytes && sha(body.toUtf8()) == resultDigest_;
}

std::optional<WorkspaceSearchResult> WorkspaceSearchAdmission::result() const
{
    if (!current() || !followup_ || stage_ != Stage::Completed || !matches_) return {};
    return WorkspaceSearchResult{action_, scope_, *matches_};
}

pr::Result<WorkspaceSearchTicket> WorkspaceSearchAdmission::prepare(const WorkspaceSearchAction& action, const QJsonArray& modelCalls)
{
    if (!current() || stage_ != Stage::Offered || generation_.isEmpty() || generation_ != action.generation ||
        action.actionId.isEmpty() || modelCalls.size() != 1) return rejected<WorkspaceSearchTicket>();
    const auto call = modelCalls.first().toObject();
    const auto query = issuedQuery(call);
    if (query.isEmpty() || call.value("id") != action.wireCallId || query != action.query) return rejected<WorkspaceSearchTicket>();
    action_ = action;
    stage_ = Stage::Prepared;
    ticket_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return pr::Result<WorkspaceSearchTicket>::success({ticket_, workspaceSearchScopeDigest(scope_)});
}

bool WorkspaceSearchAdmission::matches(const WorkspaceSearchAction& action, const QString& ticket) const
{
    return !ticket_.isEmpty() && ticket == ticket_ && action.runId == action_.runId && action.actionId == action_.actionId &&
        action.wireCallId == action_.wireCallId && action.generation == action_.generation && action.query == action_.query;
}

bool WorkspaceSearchAdmission::approve(const QString& actionId, bool allow)
{
    if (!current() || ticket_.isEmpty() || actionId != action_.actionId) return false;
    if (allow && stage_ == Stage::Prepared) { stage_ = Stage::Approved; return true; }
    if (!allow && stage_ != Stage::Completed && stage_ != Stage::Revoked) { stage_ = Stage::Revoked; return true; }
    return false;
}

QString WorkspaceSearchAdmission::approvalLabel(const QString& actionId, const QString& model, const QString& endpoint) const
{
    if (!current() || stage_ != Stage::Prepared || actionId != action_.actionId) return {};
    const auto directory = scope_.relativeDirectory.isEmpty() ? QObject::tr("工作区根目录") : scope_.relativeDirectory;
    return QObject::tr("目录：%1\n查询：%2\n模型：%3\n端点：%4\n将有界的匹配节录发送给此模型。")
        .arg(directory, action_.query, model, endpoint);
}

pr::Result<WorkspaceSearchScope> WorkspaceSearchAdmission::checkout(const WorkspaceSearchAction& action, const QString& ticket)
{
    if (!current() || stage_ != Stage::Approved || !matches(action, ticket)) return rejected<WorkspaceSearchScope>();
    stage_ = Stage::CheckedOut;
    return pr::Result<WorkspaceSearchScope>::success(scope_);
}

pr::Result<void> WorkspaceSearchAdmission::complete(const WorkspaceSearchReceipt& receipt, const QString& ticket,
                                                      const WorkspaceMatches& result)
{
    if (!current() || stage_ != Stage::CheckedOut || !matches(receipt.action, ticket) ||
        receipt.scopeSha256 != workspaceSearchScopeDigest(scope_) ||
        result.matches.size() > maxWorkspaceToolMatches || result.skippedFiles < 0) return rejected<void>();
    const auto prefix = scope_.relativeDirectory.isEmpty() ? QString{} : scope_.relativeDirectory + '/';
    for (const auto& match : result.matches) {
        if (!relativePath(match.relativeFile) || !match.relativeFile.startsWith(prefix) || !digest(match.sha256) ||
            match.line < 1 || match.line > std::numeric_limits<int>::max() || match.excerpt.size() > maxWorkspaceToolResultBytes ||
            match.excerpt.contains(QChar::Null)) return rejected<void>();
    }
    const auto body = workspaceSearchToolBody(result);
    if (body.size() > maxWorkspaceToolResultBytes || sha(body) != receipt.resultSha256) return rejected<void>();
    resultDigest_ = receipt.resultSha256;
    matches_ = result;
    stage_ = Stage::Completed;
    return pr::Result<void>::success();
}

void WorkspaceSearchAdmission::discard(const WorkspaceSearchAction& action, const QString& ticket)
{
    if (stage_ != Stage::Completed && matches(action, ticket)) stage_ = Stage::Revoked;
}

} // namespace loom_ai
