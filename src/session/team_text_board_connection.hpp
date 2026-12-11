#pragma once

#include <loom_ai/team_text_board.hpp>
#include <plugin_runtime/service.hpp>
#include <chrono>
#include <functional>
#include <optional>

namespace loom_ai {

// This read-only connection tracks the selected original Run independently of execution.
class TeamTextBoardConnection final {
public:
    using Snapshot = std::optional<ports::TeamTextBoardSnapshot>;
    using Update = std::function<void(const Snapshot&)>;

    TeamTextBoardConnection() = default;
    ~TeamTextBoardConnection();
    TeamTextBoardConnection(const TeamTextBoardConnection&) = delete;
    TeamTextBoardConnection& operator=(const TeamTextBoardConnection&) = delete;

    void attach(plugin_runtime::ServiceRef<ports::TeamTextBoardPort>, plugin_runtime::CancellationToken);
    void detach();
    bool available() const;
    bool busy() const { return flight_.has_value(); }
    void select(std::optional<ports::TeamTextIdentity>, bool live, Update);
    void poll();

private:
    using Clock = std::chrono::steady_clock;
    struct Flight {
        ports::Task task;
        std::shared_ptr<Snapshot> output;
        plugin_runtime::CancellationSource stop;
        quint64 revision;
        Clock::time_point deadline;
    };

    void restart();
    void publish(Snapshot);

    std::optional<plugin_runtime::ServiceRef<ports::TeamTextBoardPort>> service_;
    plugin_runtime::CancellationToken binding_;
    std::optional<ports::TeamTextIdentity> identity_;
    Update update_;
    Snapshot published_;
    std::optional<Flight> flight_;
    quint64 revision_ = 0;
    Clock::time_point nextQuery_{};
    bool live_ = false;
    bool queried_ = false;
};

} // namespace loom_ai
