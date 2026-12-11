#pragma once

#include <loom_ai/team_text.hpp>
#include <plugin_runtime/service.hpp>
#include <QHash>

namespace loom_ai {

class SessionController;
enum class HistoryTeamStop;

class TeamTextConnection final : public ports::TeamTextModelPort {
public:
    explicit TeamTextConnection(SessionController& owner) : owner_(owner) {}

    void attach(plugin_runtime::ServiceRef<ports::TeamTextPort>, plugin_runtime::CancellationToken);
    void detach();
    bool available() const;
    bool busy() const { return !active_.isEmpty(); }
    bool busyFor(const QString& conversation) const { return active_.contains(conversation); }
    bool cancelling(const QString& conversation) const;
    void start(const QString& text, const QString& submissionId);
    void cancelFor(const QString& conversation);
    void interrupt(const QString& conversation = {}, const QString& workspace = {});

    ports::Task generate(ports::TeamTextModelRequest, plugin_runtime::CancellationToken,
                         std::shared_ptr<ports::TeamTextModelReply>) override;

private:
    struct Operation;
    struct Call;
    using OperationPtr = std::shared_ptr<Operation>;
    using CallPtr = std::shared_ptr<Call>;

    bool canSend(const OperationPtr&) const;
    void requestStop(const OperationPtr&, HistoryTeamStop);
    void recordStop(const OperationPtr&);
    void submitToAgent(const OperationPtr&);
    void finish(const OperationPtr&);
    void clear(const OperationPtr&, const QString& error = {});
    void runModel(const OperationPtr&, const CallPtr&);
    void settleModel(const OperationPtr&, const CallPtr&, std::optional<plugin_runtime::ErrorInfo>);
    void completeCall(const OperationPtr&, const CallPtr&, std::optional<plugin_runtime::ErrorInfo>);

    SessionController& owner_;
    std::optional<plugin_runtime::ServiceRef<ports::TeamTextPort>> service_;
    plugin_runtime::CancellationToken binding_;
    std::optional<ports::TeamTextDefinition> definition_;
    QHash<QString, OperationPtr> active_;
};

} // namespace loom_ai
