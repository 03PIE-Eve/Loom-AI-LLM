#include <loom_ai/team_text_board.hpp>

#include <array>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace p = loom_ai::ports;
namespace pr = plugin_runtime;
using Role = p::TeamTextRole;
using Source = p::TeamTextBoardSource;
using Status = p::WorkflowStatus;
using Snapshot = p::TeamTextBoardSnapshot;
using Output = std::shared_ptr<std::optional<Snapshot>>;

namespace {

#define CHECK(expression) do { if (!(expression)) throw std::runtime_error(#expression); } while (false)

static_assert(std::string_view(p::teamTextBoardKey) == "loom.ai.agent.team-text-board.v1");
static_assert(std::string_view(p::teamTextBoardKey) != std::string_view(p::teamTextKey));
static_assert(std::is_same_v<decltype(&p::TeamTextBoardPort::inspect),
    p::Task (p::TeamTextBoardPort::*)(p::TeamTextIdentity, pr::CancellationToken, Output)>);
static_assert(std::is_same_v<decltype(p::TeamTextBoardRole::member), p::WorkflowMemberState>);
static_assert(!std::is_base_of_v<p::TeamTextPort, p::TeamTextBoardPort>);
static_assert(!std::is_base_of_v<p::TeamTextBoardPort, p::TeamTextPort>);

// A provider implementing the published 1.29 execution interface remains concrete.
class LegacyTeamRuntime final : public p::TeamTextPort {
public:
    std::optional<p::TeamTextDefinition> definition() const override { return {}; }
    p::Task start(p::TeamTextIdentity, pr::CancellationToken, std::shared_ptr<p::TeamTextResult>) override
    {
        return pr::completedTask();
    }
};

static_assert(!std::is_abstract_v<LegacyTeamRuntime>);

p::TeamTextIdentity identity()
{
    p::TeamTextIdentity result{{"primary-history", "original-conversation", "actual-workspace", "task-1", "run-1"},
        QString::fromLatin1(p::teamTextDefinitionId),
        p::skillPresetId("loom.summary", "1.0.0", QString(64, 'a'), "Frozen summary instructions."),
        p::teamTextInputDigest("One approved turn."), {}};
    result.modelBindingSha256 = p::teamTextModelBindingDigest(result, "vllm", "local-model", "http://127.0.0.1:8000/v1/chat/completions");
    CHECK(p::validTeamTextIdentity(result));
    return result;
}

p::TeamTextChild child(const p::TeamTextIdentity& parent, Role role)
{
    return {parent, role, p::teamTextChildId(parent, role)};
}

Snapshot snapshot(const p::TeamTextIdentity& parent, Source source = Source::Live)
{
    const auto review = source == Source::Live ? Status::Running : Status::Interrupted;
    return {parent, source, {
        {child(parent, Role::Reviewer), {"review-member", QStringLiteral("文字审阅者"), review}},
        {child(parent, Role::Summarizer), {"summary-member", QStringLiteral("文字摘要者"), Status::Completed}}
    }};
}

void scope()
{
    const auto parent = identity();
    CHECK(Snapshot{}.source == Source::Live);
    const auto live = snapshot(parent);
    const auto cold = snapshot(parent, Source::Receipt);
    const auto& [returnedIdentity, source, roles] = live;
    CHECK(p::sameTeamTextIdentity(returnedIdentity, parent) && source == Source::Live && roles.size() == 2);
    const auto& [reviewChild, reviewMember] = roles.front();
    CHECK(p::sameTeamTextChild(reviewChild, child(parent, Role::Reviewer)) && reviewMember.status == Status::Running);
    CHECK(p::validTeamTextBoard(parent, live) && p::validTeamTextBoard(parent, cold));

    for (auto field : {&p::TeamTextOwner::historyId, &p::TeamTextOwner::conversationId, &p::TeamTextOwner::workspaceId,
                       &p::TeamTextOwner::taskId, &p::TeamTextOwner::runId}) {
        auto foreign = parent;
        foreign.owner.*field = "foreign-scope";
        const auto foreignBoard = snapshot(foreign);
        CHECK(!p::validTeamTextBoard(parent, foreignBoard));
        CHECK(p::validTeamTextBoard(foreign, foreignBoard));
        auto spoofed = live;
        spoofed.roles[1].child = foreignBoard.roles[1].child;
        CHECK(!p::validTeamTextBoard(parent, spoofed));
    }

    auto otherRoute = parent;
    otherRoute.modelBindingSha256 = p::teamTextModelBindingDigest(parent, "replay", "replay-test", "local:replay");
    CHECK(!p::validTeamTextBoard(parent, snapshot(otherRoute)));
    auto otherToken = parent;
    otherToken.summarySkillToken = p::skillPresetId("loom.summary", "1.0.0", QString(64, 'b'), "A different revision.");
    CHECK(!p::validTeamTextBoard(parent, snapshot(otherToken)));
    auto otherInput = parent;
    otherInput.inputSha256 = p::teamTextInputDigest("Different input.");
    CHECK(!p::validTeamTextBoard(parent, snapshot(otherInput)));
    auto unassigned = parent;
    unassigned.owner.workspaceId.clear();
    CHECK(p::validTeamTextBoard(unassigned, snapshot(unassigned)));

    auto invalid = parent;
    invalid.definitionId = "other-team/v1";
    CHECK(!p::validTeamTextBoard(invalid, snapshot(invalid)));
    auto changed = live;
    changed.roles.pop_back();
    CHECK(!p::validTeamTextBoard(parent, changed));
    changed = live;
    changed.roles.append(changed.roles[0]);
    CHECK(!p::validTeamTextBoard(parent, changed));
    changed = live;
    std::swap(changed.roles[0], changed.roles[1]);
    CHECK(!p::validTeamTextBoard(parent, changed));
    changed = live;
    changed.roles[0] = changed.roles[1];
    CHECK(!p::validTeamTextBoard(parent, changed));
    changed = live;
    changed.roles[0].child.childId = changed.roles[1].child.childId;
    CHECK(!p::validTeamTextBoard(parent, changed));
    changed = live;
    changed.roles[1].child.role = static_cast<Role>(88);
    CHECK(!p::validTeamTextBoard(parent, changed));
}

void metadata()
{
    const auto parent = identity();
    const auto live = snapshot(parent);
    auto changed = live;
    changed.source = static_cast<Source>(88);
    CHECK(!p::validTeamTextBoard(parent, changed));
    const std::array all{Status::Pending, Status::Running, Status::Completed, Status::Failed, Status::Cancelled,
                         Status::Interrupted, static_cast<Status>(88)};
    for (const auto status : all) {
        changed = live;
        changed.roles[0].member.status = status;
        changed.roles[1].member.status = status;
        const bool terminal = status == Status::Completed || status == Status::Failed || status == Status::Cancelled;
        CHECK(p::validTeamTextBoard(parent, changed) == (terminal || status == Status::Pending || status == Status::Running));
        changed.source = Source::Receipt;
        CHECK(p::validTeamTextBoard(parent, changed) == (terminal || status == Status::Interrupted));
    }

    changed = live;
    changed.roles[1].member.id = changed.roles[0].member.id;
    CHECK(!p::validTeamTextBoard(parent, changed));
    for (const auto memberField : {&p::WorkflowMemberState::id, &p::WorkflowMemberState::label}) {
        changed = live;
        changed.roles[0].member.*memberField = QString(256, 'a');
        CHECK(p::validTeamTextBoard(parent, changed));
        const std::array invalid{
            QString{}, QStringLiteral(" lead"), QStringLiteral("trail "), QStringLiteral("tab\tinside"),
            QStringLiteral("line\nseparator"), QString(QChar(ushort(0x2028))), QString(QChar(ushort(0x2029))),
            QStringLiteral("null") + QChar::Null, QString(QChar(ushort(0xd800))), QString(257, 'a')
        };
        for (const auto& value : invalid) {
            changed.roles[0].member.*memberField = value;
            CHECK(!p::validTeamTextBoard(parent, changed));
        }
    }
}

// Consumer stand-in for the optional read-only port, with a deliberate handoff
// to model a query that is cancelled after scheduling and before delivery.
class FixtureBoard final : public p::TeamTextBoardPort {
public:
    explicit FixtureBoard(Snapshot board) : stored_(std::move(board)) {}

    p::Task inspect(p::TeamTextIdentity expected, pr::CancellationToken cancel, Output output) override
    {
        if (!output || !p::validTeamTextIdentity(expected))
            return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Invalid board read"));
        CHECK(!pending_);
        pending_.emplace(Read{std::move(expected), std::move(cancel), std::move(output), {}});
        return pending_->done.task();
    }

    void deliver(bool fail = false)
    {
        CHECK(pending_.has_value());
        auto read = std::move(*pending_);
        pending_.reset();
        if (read.cancel.isCancellationRequested()) {
            read.done.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "Board query cancelled"));
        } else if (fail) {
            read.done.reject(pr::makeError(pr::ErrorCode::CallbackFailed, "Board read failure"));
        } else {
            if (p::sameTeamTextIdentity(read.expected, stored_.identity)) *read.output = stored_;
            else read.output->reset();
            read.done.resolve();
        }
    }

private:
    struct Read {
        p::TeamTextIdentity expected;
        pr::CancellationToken cancel;
        Output output;
        pr::Promise<void> done;
    };

    const Snapshot stored_;
    std::optional<Read> pending_;
};

void failed(const p::Task& task, pr::ErrorCode code)
{
    const auto result = task.tryResult();
    CHECK(result && !result->hasValue() && result->error().code == code);
}

void succeeded(const p::Task& task)
{
    const auto result = task.tryResult();
    CHECK(result && result->hasValue());
}

void readOnly()
{
    const auto parent = identity();
    for (const auto kind : {Source::Live, Source::Receipt}) {
        const auto original = snapshot(parent, kind);
        FixtureBoard fixture(original);
        p::TeamTextBoardPort& port = fixture;
        auto output = std::make_shared<std::optional<Snapshot>>();

        auto first = port.inspect(parent, {}, output);
        CHECK(!first.isReady() && !output->has_value());
        fixture.deliver();
        succeeded(first);
        CHECK(p::validTeamTextBoard(parent, **output) && output->value().source == kind);
        output->value().roles[0].member.label = "Caller-local mutation";
        const auto repeated = port.inspect(parent, {}, output);
        fixture.deliver();
        succeeded(repeated);
        CHECK(output->value().roles[0].member.label == original.roles[0].member.label);

        const auto otherSource = kind == Source::Live ? Source::Receipt : Source::Live;
        *output = snapshot(parent, otherSource);
        pr::CancellationSource withdrawal;
        const auto abandoned = port.inspect(parent, withdrawal.token(), output);
        withdrawal.requestCancel();
        fixture.deliver();
        failed(abandoned, pr::ErrorCode::OperationCancelled);
        const auto preCancelled = port.inspect(parent, withdrawal.token(), output);
        fixture.deliver();
        failed(preCancelled, pr::ErrorCode::OperationCancelled);
        CHECK(output->value().source == otherSource);

        const auto unreadable = port.inspect(parent, {}, output);
        fixture.deliver(true);
        failed(unreadable, pr::ErrorCode::CallbackFailed);
        CHECK(output->value().source == otherSource);
        auto invalid = parent;
        invalid.owner.runId.clear();
        failed(port.inspect(invalid, {}, output), pr::ErrorCode::InvalidArgument);
        failed(port.inspect(parent, {}, {}), pr::ErrorCode::InvalidArgument);
        CHECK(output->value().source == otherSource);

        auto other = parent;
        other.owner.historyId = "other-history";
        const auto hidden = port.inspect(other, {}, output);
        fixture.deliver();
        succeeded(hidden);
        CHECK(!output->has_value());
    }
}

} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "scope") scope();
        else if (mode == "metadata") metadata();
        else if (mode == "read_only") readOnly();
        else throw std::runtime_error("Unknown board contract test mode");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
