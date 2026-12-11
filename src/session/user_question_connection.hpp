#pragma once

#include "history_store.hpp"
#include "model_gateway.hpp"
#include <QHash>
#include <loom_ai/user_question.hpp>

namespace loom_ai {

inline constexpr char userQuestionPreset[] = "user-question";

class SessionController;

class UserQuestionConnection final {
public:
    explicit UserQuestionConnection(SessionController& owner) : owner_(owner) {}

    void attach(plugin_runtime::ServiceRef<ports::UserQuestionPort>, plugin_runtime::CancellationToken);
    void detach();
    bool available() const;
    bool current(quint64 generation) const;
    quint64 generation() const { return generation_; }
    plugin_runtime::CancellationToken lifetime() const { return lifetime_; }

    static QJsonArray freeze(const QVector<ModelMessage>& previous, const QString& prompt);
    void start(HistoryUserQuestion, quint64 generation, plugin_runtime::CancellationToken);
    void selectRecords(QVector<HistoryUserQuestion> records) { records_ = std::move(records); }
    void render();
    void submit(const QString& runId, const ports::UserQuestionSubmission&);
    void cancel(const QString& runId, const QByteArray& digest);
    void stopFor(const QString& conversation);
    void stopForWorkspace(const QString& workspace);
    bool busy() const { return !active_.isEmpty(); }
    bool busyFor(const QString& conversation) const { return active_.contains(conversation); }
    bool waitingFor(const QString& conversation) const;

private:
    struct Operation;
    const HistoryUserQuestion* currentRecord() const;
    bool inCurrentScope(const HistoryUserQuestion&) const;
    bool routeMatches(const HistoryUserQuestion&) const;
    bool canAct(const HistoryUserQuestion&) const;
    void drive(const std::shared_ptr<Operation>&, HistoryUserQuestion record, bool initial);
    void finish(const std::shared_ptr<Operation>&, const HistoryUserQuestion&, const ports::UserQuestionResult*,
                const QString& error = {});
    void release(const std::shared_ptr<Operation>&, const QString& error = {});

    SessionController& owner_;
    std::optional<plugin_runtime::ServiceRef<ports::UserQuestionPort>> service_;
    plugin_runtime::CancellationToken lifetime_;
    quint64 generation_ = 0;
    QVector<HistoryUserQuestion> records_;
    QHash<QString, std::shared_ptr<Operation>> active_;
};

} // namespace loom_ai
