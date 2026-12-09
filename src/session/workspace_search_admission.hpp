#pragma once

#include <loom_ai/workspace_query_tool.hpp>
#include <QHash>
#include <optional>
#include <variant>

namespace loom_ai {

struct WorkspaceSearchResult {
    ports::WorkspaceSearchAction action;
    ports::WorkspaceSearchScope scope;
    ports::WorkspaceMatches matches;
};

struct WorkspaceQuerySearchResult {
    ports::WorkspaceQueryAction action;
    ports::WorkspaceSearchScope scope;
    ports::WorkspaceQueryResult matches;
};

class WorkspaceSearchAdmission {
public:
    WorkspaceSearchAdmission(ports::WorkspaceSearchScope, std::function<bool()> current, std::function<bool()> patternsCurrent = {});

    bool current() const;
    bool beginModelCall(const QVector<ports::ToolDescription>&, bool followup);
    void finishModelCall();
    bool validResponse(const QJsonArray& calls) const;
    bool verifyContinuation(const QString& tool, const QString& wireId, const QString& body) const;
    std::optional<WorkspaceSearchResult> result() const;
    std::optional<WorkspaceQuerySearchResult> queryResult() const;

    plugin_runtime::Result<ports::WorkspaceSearchTicket> prepare(const ports::WorkspaceSearchAction&, const QJsonArray& modelCalls);
    plugin_runtime::Result<ports::WorkspaceSearchScope> checkout(const ports::WorkspaceSearchAction&, const QString& ticket);
    plugin_runtime::Result<void> complete(const ports::WorkspaceSearchReceipt&, const QString& ticket, const ports::WorkspaceMatches&);
    void discard(const ports::WorkspaceSearchAction&, const QString& ticket);
    plugin_runtime::Result<ports::WorkspaceSearchTicket> prepare(const ports::WorkspaceQueryAction&, const QJsonArray& modelCalls);
    plugin_runtime::Result<ports::WorkspaceSearchScope> checkout(const ports::WorkspaceQueryAction&, const QString& ticket);
    plugin_runtime::Result<void> complete(const ports::WorkspaceQueryReceipt&, const QString& ticket, const ports::WorkspaceQueryResult&);
    void discard(const ports::WorkspaceQueryAction&, const QString& ticket);
    bool approve(const QString& actionId, bool allow);
    QString approvalLabel(const QString& actionId, const QString& model, const QString& endpoint) const;

    static bool validScope(const ports::WorkspaceSearchScope&);

private:
    enum class Stage { Offered, Prepared, Approved, CheckedOut, Receipted, FollowingUp, Replied, Revoked };
    struct Action {
        QString run, local, wire, tool, generation, pattern, include;
        bool operator==(const Action&) const;
        static Action from(const ports::WorkspaceSearchAction&);
        static Action from(const ports::WorkspaceQueryAction&);
    };
    bool patternsAvailable() const;
    bool revocable() const;
    bool matches(const Action&, const QString& ticket) const;
    plugin_runtime::Result<ports::WorkspaceSearchTicket> prepare(Action, const QJsonArray& calls);
    plugin_runtime::Result<ports::WorkspaceSearchScope> checkout(const Action&, const QString& ticket);
    void discard(const Action&, const QString& ticket);
    bool receiptMatches(const Action&, const QString& ticket, const QByteArray& scope) const;
    bool acceptBody(const QByteArray& body, const QByteArray& digest);

    ports::WorkspaceSearchScope scope_;
    std::function<bool()> current_, patternsCurrent_;
    Stage stage_ = Stage::Offered;
    QHash<QString, QString> generations_;
    QString ticket_;
    Action action_;
    std::variant<std::monostate, ports::WorkspaceMatches, ports::WorkspaceQueryResult> matches_;
    QByteArray resultDigest_;
};

} // namespace loom_ai
