#pragma once

#include <loom_ai/workspace_search_tool.hpp>
#include <optional>

namespace loom_ai {

struct WorkspaceSearchResult {
    ports::WorkspaceSearchAction action;
    ports::WorkspaceSearchScope scope;
    ports::WorkspaceMatches matches;
};

class WorkspaceSearchAdmission {
public:
    WorkspaceSearchAdmission(ports::WorkspaceSearchScope, std::function<bool()> current);

    bool current() const;
    bool beginModelCall(const QVector<ports::ToolDescription>&, bool followup);
    static bool validResponse(const QJsonArray& calls);
    bool verifyContinuation(const QString& wireId, const QString& body) const;
    std::optional<WorkspaceSearchResult> result() const;

    plugin_runtime::Result<ports::WorkspaceSearchTicket> prepare(const ports::WorkspaceSearchAction&, const QJsonArray& modelCalls);
    plugin_runtime::Result<ports::WorkspaceSearchScope> checkout(const ports::WorkspaceSearchAction&, const QString& ticket);
    plugin_runtime::Result<void> complete(const ports::WorkspaceSearchReceipt&, const QString& ticket, const ports::WorkspaceMatches&);
    void discard(const ports::WorkspaceSearchAction&, const QString& ticket);
    bool approve(const QString& actionId, bool allow);
    QString approvalLabel(const QString& actionId, const QString& model, const QString& endpoint) const;

    static bool validScope(const ports::WorkspaceSearchScope&);

private:
    enum class Stage { Offered, Prepared, Approved, CheckedOut, Completed, Revoked };
    bool matches(const ports::WorkspaceSearchAction&, const QString& ticket) const;

    ports::WorkspaceSearchScope scope_;
    std::function<bool()> current_;
    Stage stage_ = Stage::Offered;
    QString generation_, ticket_;
    bool followup_ = false;
    ports::WorkspaceSearchAction action_;
    std::optional<ports::WorkspaceMatches> matches_;
    QByteArray resultDigest_;
};

} // namespace loom_ai
