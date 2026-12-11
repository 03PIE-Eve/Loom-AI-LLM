#include "team_text_board_connection.hpp"

#include <algorithm>
#include <utility>

namespace loom_ai {
namespace pr = plugin_runtime;
using namespace ports;

namespace {
constexpr auto queryInterval = std::chrono::milliseconds(250);
constexpr auto queryDeadline = std::chrono::seconds(2);

bool sameSnapshot(const TeamTextBoardConnection::Snapshot& left, const TeamTextBoardConnection::Snapshot& right)
{
    if (!left || !right) return left.has_value() == right.has_value();
    // The identity and role order were validated before publication and are fixed for this selection.
    return left->source == right->source &&
        std::equal(left->roles.cbegin(), left->roles.cend(), right->roles.cbegin(), [](const auto& a, const auto& b) {
            return a.member.id == b.member.id && a.member.label == b.member.label && a.member.status == b.member.status;
        });
}
}

TeamTextBoardConnection::~TeamTextBoardConnection()
{
    if (flight_) flight_->stop.requestCancel();
}

bool TeamTextBoardConnection::available() const
{
    return service_ && !binding_.isCancellationRequested();
}

void TeamTextBoardConnection::attach(pr::ServiceRef<TeamTextBoardPort> service, pr::CancellationToken binding)
{
    service_ = std::move(service);
    binding_ = std::move(binding);
    restart();
}

void TeamTextBoardConnection::detach()
{
    if (!service_) return;
    service_.reset();
    restart();
}

void TeamTextBoardConnection::restart()
{
    ++revision_;
    queried_ = false;
    nextQuery_ = {};
    // Keep the slot until the previous supplier has actually finished using the output.
    if (flight_) flight_->stop.requestCancel();
    publish({});
}

void TeamTextBoardConnection::select(std::optional<TeamTextIdentity> identity, bool live, Update update)
{
    if (identity && !validTeamTextIdentity(*identity)) identity.reset();
    if (!identity) live = false;
    const bool same = live == live_ && ((!identity && !identity_) ||
        (identity && identity_ && sameTeamTextIdentity(*identity, *identity_)));
    if (!same) {
        identity_ = std::move(identity);
        live_ = live;
        restart();
    }
    update_ = identity_ ? std::move(update) : Update{};
}

void TeamTextBoardConnection::publish(Snapshot next)
{
    if (sameSnapshot(published_, next)) return;
    published_ = next;
    if (auto notify = update_) notify(next);
}

void TeamTextBoardConnection::poll()
{
    if (service_ && !available()) detach();
    const auto now = Clock::now();
    if (flight_) {
        const auto result = flight_->task.tryResult();
        if (!result) {
            if (now >= flight_->deadline && !flight_->stop.token().isCancellationRequested()) {
                flight_->stop.requestCancel();
                publish({});
            }
            return;
        }
        auto finished = std::move(*flight_);
        flight_.reset();
        if (finished.revision == revision_ && available() && !finished.stop.token().isCancellationRequested()) {
            const auto& output = *finished.output;
            const bool valid = result->hasValue() && now < finished.deadline && output &&
                validTeamTextBoard(*identity_, *output);
            publish(valid ? output : Snapshot{});
        }
    }

    if (!identity_ || !available() || now < nextQuery_) return;
    if (queried_ && (!live_ || (published_ && published_->source == TeamTextBoardSource::Receipt))) return;
    auto output = std::make_shared<Snapshot>();
    pr::CancellationSource stop;
    const auto revision = revision_;
    queried_ = true;
    nextQuery_ = now + queryInterval;
    auto task = service_->invoke([identity = *identity_, token = stop.token(), output](TeamTextBoardPort& port) {
        return port.inspect(identity, token, output);
    });
    flight_.emplace(Flight{std::move(task), std::move(output), std::move(stop), revision, now + queryDeadline});
}

} // namespace loom_ai
