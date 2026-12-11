#include <loom_ai/team_text.hpp>

#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace p = loom_ai::ports;
namespace pr = plugin_runtime;
using Role = p::TeamTextRole;

namespace {

#define CHECK(expression) do { if (!(expression)) throw std::runtime_error(#expression); } while (false)

static_assert(std::is_same_v<p::TeamTextOwner, p::WorkflowOwner>);
static_assert(std::string_view(p::teamTextKey) == "loom.ai.agent.team-text.v1");
static_assert(std::string_view(p::teamTextModelKey) == "loom.ai.model.team-text.v1");
static_assert(std::is_same_v<decltype(&p::TeamTextPort::definition),
    std::optional<p::TeamTextDefinition> (p::TeamTextPort::*)() const>);
static_assert(std::is_same_v<decltype(&p::TeamTextPort::start), p::Task (p::TeamTextPort::*)(
    p::TeamTextIdentity, pr::CancellationToken, std::shared_ptr<p::TeamTextResult>)>);
static_assert(std::is_same_v<decltype(&p::TeamTextModelPort::generate), p::Task (p::TeamTextModelPort::*)(
    p::TeamTextModelRequest, pr::CancellationToken, std::shared_ptr<p::TeamTextModelReply>)>);

const auto input = QStringLiteral("Original approved text\n需要核对的内容");
const auto instructions = QStringLiteral("Summarize the approved text in three sections.");
const auto provider = QStringLiteral("vllm");
const auto model = QStringLiteral("local-test");
const auto endpoint = QStringLiteral("http://127.0.0.1:8000/v1/chat/completions");

QString summaryToken(const QString& text = instructions)
{
    return p::skillPresetId(QStringLiteral("loom.summary"), QStringLiteral("1.0.0"), QString(64, 'a'), text);
}

p::TeamTextIdentity identity()
{
    p::TeamTextIdentity frozen{{"origin-history", "original-conversation", "actual-workspace", "parent-task", "parent-run"},
                               QString::fromLatin1(p::teamTextDefinitionId), summaryToken(), p::teamTextInputDigest(input), {}};
    frozen.modelBindingSha256 = p::teamTextModelBindingDigest(frozen, provider, model, endpoint);
    CHECK(p::validTeamTextIdentity(frozen));
    return frozen;
}

p::TeamTextChild child(const p::TeamTextIdentity& parent, Role role)
{
    return {parent, role, p::teamTextChildId(parent, role)};
}

void scope()
{
    const auto frozen = identity();
    const p::TeamTextDefinition definition{QString::fromLatin1(p::teamTextDefinitionId), QStringLiteral("Review and summarize"),
                                           frozen.summarySkillToken};
    CHECK(p::validTeamTextDefinition(definition));
    auto definitionChanged = definition;
    definitionChanged.id = "review-and-summary/v2";
    CHECK(!p::validTeamTextDefinition(definitionChanged));
    definitionChanged = definition;
    definitionChanged.summarySkillToken = p::skillPresetId("external.summary", "1.0.0", QString(64, 'a'), instructions);
    CHECK(!p::validTeamTextDefinition(definitionChanged));
    CHECK(p::validTeamTextDefinition(definition) && p::sameTeamTextIdentity(frozen, identity()));

    const auto reviewer = child(frozen, Role::Reviewer);
    const auto summarizer = child(frozen, Role::Summarizer);
    CHECK(frozen.inputSha256 == "d90c788160e859b5a8ab6c29c41a3ed963377b24220b000a41a62acdebe90232");
    CHECK(frozen.modelBindingSha256 == "bb26ac864c8fac13c8d1284bed342677f5371ab671e0083920d944edae64e803");
    CHECK(reviewer.childId == "df7bb0218fbd84df6bef29004c11e8259a8d32273f379cfaad5af00590d4d8e0");
    CHECK(summarizer.childId == "6072d476d93a7b46e17e67f29312d13bdf939b84ac578740696477259179327f");
    CHECK(p::validTeamTextChild(reviewer) && p::validTeamTextChild(summarizer));
    CHECK(reviewer.childId != summarizer.childId && !p::sameTeamTextChild(reviewer, summarizer));
    CHECK(p::sameTeamTextChild(reviewer, child(identity(), Role::Reviewer)));
    CHECK(!p::validTeamTextChild(child(frozen, static_cast<Role>(91))));
    for (auto field : {&p::TeamTextOwner::historyId, &p::TeamTextOwner::conversationId, &p::TeamTextOwner::workspaceId,
                       &p::TeamTextOwner::taskId, &p::TeamTextOwner::runId}) {
        auto changed = frozen;
        changed.owner.*field = "foreign";
        CHECK(p::validTeamTextIdentity(changed) && !p::sameTeamTextIdentity(frozen, changed));
        CHECK(p::teamTextChildId(changed, Role::Reviewer) != reviewer.childId);
        auto stolen = reviewer;
        stolen.parent = changed;
        CHECK(!p::validTeamTextChild(stolen));
        changed.owner.*field = " invalid ";
        CHECK(!p::validTeamTextIdentity(changed));
    }
    auto unassigned = frozen;
    unassigned.owner.workspaceId.clear();
    CHECK(p::validTeamTextIdentity(unassigned) && !p::sameTeamTextIdentity(frozen, unassigned));

    auto changed = frozen;
    changed.inputSha256 = p::teamTextInputDigest(input + ' ');
    CHECK(!changed.inputSha256.isEmpty() && changed.inputSha256 != frozen.inputSha256);
    CHECK(!p::sameTeamTextIdentity(frozen, changed) && p::teamTextChildId(changed, Role::Reviewer) != reviewer.childId);
    CHECK(p::teamTextModelBindingDigest(changed, provider, model, endpoint) != frozen.modelBindingSha256);
    changed = frozen;
    changed.summarySkillToken = summaryToken(instructions + '!');
    CHECK(p::validTeamTextIdentity(changed) && !p::sameTeamTextIdentity(frozen, changed));
    CHECK(p::teamTextChildId(changed, Role::Summarizer) != summarizer.childId);
    CHECK(p::teamTextModelBindingDigest(changed, provider, model, endpoint) != frozen.modelBindingSha256);
    changed = frozen;
    changed.modelBindingSha256[0] = 'G';
    CHECK(!p::validTeamTextIdentity(changed));
    CHECK(p::teamTextModelBindingDigest(frozen, provider, "other-model", endpoint) != frozen.modelBindingSha256);
    CHECK(p::teamTextModelBindingDigest(frozen, provider, model, endpoint + '2') != frozen.modelBindingSha256);
    CHECK(p::teamTextModelBindingDigest(frozen, provider, model, endpoint) == frozen.modelBindingSha256);
    CHECK(!p::teamTextModelBindingDigest(frozen, "replay", model, {}).isEmpty());
    CHECK(p::teamTextModelBindingDigest(frozen, {}, model, endpoint).isEmpty());
    CHECK(p::teamTextInputDigest(" \t\n").isEmpty());
    CHECK(p::teamTextInputDigest(input + QChar::Null).isEmpty());
    CHECK(p::teamTextInputDigest(QString(QChar(ushort(0xd800)))).isEmpty());
}

void wire()
{
    const auto frozen = identity();
    const auto reviewer = child(frozen, Role::Reviewer);
    const auto summarizer = child(frozen, Role::Summarizer);
    const p::TeamTextModelRequest review{reviewer, {}};
    const p::TeamTextModelRequest summary{summarizer, instructions};
    // The request wire carries exactly the role identity and optional frozen instructions.
    const auto& [boundChild, roleInstructions] = summary;
    CHECK(p::sameTeamTextChild(boundChild, summarizer) && roleInstructions == instructions);
    CHECK(p::validTeamTextModelRequest(review) && p::validTeamTextModelRequest(summary));
    CHECK(!p::validTeamTextModelRequest({reviewer, instructions}));
    CHECK(!p::validTeamTextModelRequest({summarizer, {}}));
    CHECK(!p::validTeamTextModelRequest({summarizer, instructions + ' '}));
    auto spoof = summary;
    spoof.child.role = Role::Reviewer;
    spoof.instructions.clear();
    CHECK(!p::validTeamTextModelRequest(spoof));
    spoof = summary;
    spoof.child.childId = reviewer.childId;
    CHECK(!p::validTeamTextModelRequest(spoof));
    spoof = summary;
    spoof.child.parent.summarySkillToken = "skill:loom.summary@1.0.0";
    CHECK(!p::validTeamTextModelRequest(spoof));

    const p::TeamTextModelReply reply{reviewer, "One review result"};
    const auto& [echo, text] = reply;
    CHECK(p::sameTeamTextChild(echo, reviewer) && !text.isEmpty());
    CHECK(p::validTeamTextModelReply(reviewer, reply));
    CHECK(!p::validTeamTextModelReply(summarizer, reply));
    CHECK(!p::validTeamTextModelReply(reviewer, {reviewer, "  "}));
    CHECK(!p::validTeamTextModelReply(reviewer, {reviewer, QStringLiteral("result") + QChar::Null}));
    auto foreign = frozen;
    foreign.owner.conversationId = "another-conversation";
    CHECK(!p::validTeamTextModelReply(reviewer, {child(foreign, Role::Reviewer), reply.text}));
}

void results()
{
    using Status = p::TeamTextRoleStatus;
    using Error = p::TeamTextRoleError;
    const auto frozen = identity();
    const auto reviewer = child(frozen, Role::Reviewer);
    const auto summarizer = child(frozen, Role::Summarizer);
    p::TeamTextResult both{frozen, {{reviewer, Status::Completed, Error::None, "review"},
                                   {summarizer, Status::Completed, Error::None, "summary"}}};
    CHECK(p::validTeamTextResult(frozen, both));
    auto changed = both;
    changed.roles.pop_back();
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed = both;
    std::swap(changed.roles[0], changed.roles[1]);
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed = both;
    changed.roles[1] = changed.roles[0];
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed = both;
    changed.roles[1].child.childId = reviewer.childId;
    CHECK(!p::validTeamTextResult(frozen, changed));
    auto other = frozen;
    other.owner.runId = "foreign-parent";
    other.modelBindingSha256 = p::teamTextModelBindingDigest(other, provider, model, endpoint);
    auto foreignResult = both;
    foreignResult.identity = other;
    foreignResult.roles[0].child = child(other, Role::Reviewer);
    foreignResult.roles[1].child = child(other, Role::Summarizer);
    CHECK(!p::validTeamTextResult(frozen, foreignResult));
    CHECK(p::validTeamTextResult(other, foreignResult));

    changed = both;
    changed.roles[1].child = child(other, Role::Summarizer);
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed.roles[1] = {summarizer, Status::Completed, Error::None, {}};
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed.roles[1] = {summarizer, Status::Completed, Error::Refused, "summary"};
    CHECK(!p::validTeamTextResult(frozen, changed));
    for (const auto error : {Error::Refused, Error::Unavailable, Error::ModelFailed, Error::InvalidReply}) {
        changed.roles[1] = {summarizer, Status::Failed, error, {}};
        CHECK(p::validTeamTextResult(frozen, changed));
        changed.roles[1].text = "untrusted partial text";
        CHECK(!p::validTeamTextResult(frozen, changed));
    }
    changed.roles[1] = {summarizer, Status::Failed, Error::None, {}};
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed.roles[1] = {summarizer, Status::Cancelled, Error::None, {}};
    CHECK(p::validTeamTextResult(frozen, changed));
    changed.roles[1].error = Error::ModelFailed;
    CHECK(!p::validTeamTextResult(frozen, changed));
    changed.roles[1] = {summarizer, static_cast<Status>(97), Error::None, {}};
    CHECK(!p::validTeamTextResult(frozen, changed));
}

// Consumer stand-in: verifies the public contract can express independent
// admissions. Agent concurrency and the real model owner's policy are outside this test.
class FakeOwner final : public p::TeamTextModelPort {
public:
    explicit FakeOwner(p::TeamTextIdentity authority) : authority_(std::move(authority)) {}

    p::Task generate(p::TeamTextModelRequest request, pr::CancellationToken token,
                     std::shared_ptr<p::TeamTextModelReply> output) override
    {
        if (!output || !p::validTeamTextModelRequest(request) ||
            !p::sameTeamTextIdentity(request.child.parent, authority_) || slot(request.child.role).admitted)
            return pr::failedTask(pr::makeError(pr::ErrorCode::ConfigConflict, "Unapproved child"));
        auto& pending = slot(request.child.role);
        pending.admitted = true;
        pending.child = std::move(request.child);
        pending.stop = std::move(token);
        pending.output = std::move(output);
        ++admissions;
        return pending.done.task();
    }

    void settle(Role role, const QString& text)
    {
        auto& pending = slot(role);
        CHECK(pending.admitted && pending.output);
        if (pending.stop.isCancellationRequested())
            pending.done.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "Child was cancelled"));
        else {
            *pending.output = {pending.child, text};
            pending.done.resolve();
        }
        pending.output.reset();
    }

    int admissions = 0;

private:
    struct Pending {
        bool admitted = false;
        p::TeamTextChild child;
        pr::CancellationToken stop;
        std::shared_ptr<p::TeamTextModelReply> output;
        pr::Promise<void> done;
    };
    Pending& slot(Role role) { return slots_[role == Role::Reviewer ? 0 : 1]; }

    p::TeamTextIdentity authority_;
    std::array<Pending, 2> slots_;
};

void rejected(const p::Task& task, pr::ErrorCode code)
{
    CHECK(task.isReady() && !task.tryResult()->hasValue() && task.tryResult()->error().code == code);
}

void fakeOwner()
{
    const auto frozen = identity();
    FakeOwner owner(frozen);
    const auto reviewer = child(frozen, Role::Reviewer);
    const auto summarizer = child(frozen, Role::Summarizer);
    const auto review = std::make_shared<p::TeamTextModelReply>();
    const auto summary = std::make_shared<p::TeamTextModelReply>();
    const auto denied = std::make_shared<p::TeamTextModelReply>();
    auto foreign = frozen;
    foreign.owner.workspaceId = "unapproved-workspace";
    foreign.modelBindingSha256 = p::teamTextModelBindingDigest(foreign, provider, model, endpoint);
    const p::TeamTextModelRequest foreignRequest{child(foreign, Role::Reviewer), {}};
    CHECK(p::validTeamTextModelRequest(foreignRequest));
    rejected(owner.generate(foreignRequest, {}, denied), pr::ErrorCode::ConfigConflict);
    rejected(owner.generate({summarizer, instructions + '!'}, {}, denied), pr::ErrorCode::ConfigConflict);
    CHECK(owner.admissions == 0 && denied->text.isEmpty());

    pr::CancellationSource stopReview;
    const auto reviewTask = owner.generate({reviewer, {}}, stopReview.token(), review);
    const auto summaryTask = owner.generate({summarizer, instructions}, {}, summary);
    CHECK(!reviewTask.isReady() && !summaryTask.isReady() && owner.admissions == 2);
    rejected(owner.generate({reviewer, {}}, {}, denied), pr::ErrorCode::ConfigConflict);
    stopReview.requestCancel();
    owner.settle(Role::Summarizer, "summary completed before review drained");
    CHECK(summaryTask.isReady() && summaryTask.tryResult()->hasValue() && !reviewTask.isReady());
    CHECK(p::validTeamTextModelReply(summarizer, *summary));
    owner.settle(Role::Reviewer, "late text must remain private");
    rejected(reviewTask, pr::ErrorCode::OperationCancelled);
    rejected(owner.generate({summarizer, instructions}, {}, denied), pr::ErrorCode::ConfigConflict);
    CHECK(review->text.isEmpty() && denied->text.isEmpty() && owner.admissions == 2);
}

} // namespace

int main(int argc, char** argv)
{
    try {
        CHECK(argc == 2);
        const std::string_view mode = argv[1];
        if (mode == "scope") scope();
        else if (mode == "wire") wire();
        else if (mode == "results") results();
        else if (mode == "fake_owner") fakeOwner();
        else return 2;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
