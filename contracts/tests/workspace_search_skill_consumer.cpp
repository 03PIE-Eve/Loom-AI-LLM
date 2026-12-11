#include <loom_ai/workspace_search_skill.hpp>

#include <QCryptographicHash>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace p = loom_ai::ports;
namespace pr = plugin_runtime;

namespace {
using Activation = p::WorkspaceSearchSkillActivation;
using Cancel = pr::CancellationToken;

#define CHECK(expression) do { if (!(expression)) throw std::runtime_error(#expression); } while (false)

static_assert(std::string_view(p::workspaceSearchSkillId) == "loom.workspace-search-review");
static_assert(std::string_view(p::workspaceSearchSkillModelKey) == "loom.ai.model.workspace-search-skill.v1");
static_assert(std::string_view(p::workspaceSearchSkillModelKey) != p::skillModelKey);
static_assert(!std::is_base_of_v<p::SkillModelPort, p::WorkspaceSearchSkillModelPort>);
static_assert(std::is_same_v<decltype(&p::WorkspaceSearchSkillModelPort::activate),
    p::Task (p::WorkspaceSearchSkillModelPort::*)(Activation, Cancel)>);

const auto instructions = QStringLiteral("先检索获准的工作区。\n引用匹配行，再给出审阅结论。");
const auto runId = QStringLiteral("workspace-review-run.1");
const auto toolGeneration = QStringLiteral("literal-binding.17");

QString preset(const QString& version = QStringLiteral("1.0.0"), const QString& prompt = instructions)
{
    return p::skillPresetId(QString::fromLatin1(p::workspaceSearchSkillId), version, QString(64, 'a'), prompt);
}

Activation approved()
{
    return {runId, preset(), instructions, toolGeneration};
}

void identity()
{
    const auto selected = preset();
    const auto hash = QCryptographicHash::hash(instructions.toUtf8(), QCryptographicHash::Sha256).toHex();
    CHECK(!selected.isEmpty() && p::isWorkspaceSearchSkillPreset(selected));
    CHECK(p::skillCommandName(selected) == QString::fromLatin1(p::workspaceSearchSkillId) &&
          selected.endsWith(QStringLiteral(".") + QString::fromLatin1(hash)));
    CHECK(!p::isWorkspaceSearchSkillPreset(QString::fromLatin1(p::workspaceSearchSkillId)));
    CHECK(!p::isWorkspaceSearchSkillPreset(selected + ' '));
    CHECK(!p::isWorkspaceSearchSkillPreset(selected.left(selected.size() - 1)));
    CHECK(!p::isWorkspaceSearchSkillPreset(p::skillPresetId("loom.summary", "1.0.0", QString(64, 'a'), instructions)));
    CHECK(!p::isWorkspaceSearchSkillPreset(p::skillPresetId("loom.workspace-search-review-extra", "1.0.0", QString(64, 'a'), instructions)));
}

void activation()
{
    const auto selected = approved();
    CHECK(p::matchesWorkspaceSearchSkillActivation(selected, runId, selected.presetId, toolGeneration));
    CHECK(!p::matchesWorkspaceSearchSkillActivation(selected, runId + "-other", selected.presetId, toolGeneration));
    CHECK(!p::matchesWorkspaceSearchSkillActivation(selected, runId, preset("1.0.1"), toolGeneration));
    CHECK(!p::matchesWorkspaceSearchSkillActivation(selected, runId, selected.presetId, toolGeneration + "-other"));

    auto changed = selected;
    changed.presetId = preset("1.0.1");
    CHECK(p::isWorkspaceSearchSkillPreset(changed.presetId));
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, toolGeneration));
    changed = selected;
    changed.presetId = p::skillPresetId(QString::fromLatin1(p::workspaceSearchSkillId), "1.0.0", QString(64, 'b'), instructions);
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, toolGeneration));
    changed = selected;
    changed.instructions += '\n';
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, toolGeneration));
    changed.presetId = preset("1.0.0", changed.instructions);
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, toolGeneration));
    changed = selected;
    changed.instructions.append(QChar::Null);
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, toolGeneration));
    changed = selected;
    changed.presetId = p::skillPresetId("loom.summary", "1.0.0", QString(64, 'a'), instructions);
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, changed.presetId, toolGeneration));
    changed = selected;
    changed.toolGeneration.clear();
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, {}));
    changed = selected;
    changed.runId.clear();
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, {}, selected.presetId, toolGeneration));
    changed.runId = runId + QChar(QChar::Null);
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, changed.runId, selected.presetId, toolGeneration));
    changed = selected;
    changed.toolGeneration += '\n';
    CHECK(!p::matchesWorkspaceSearchSkillActivation(changed, runId, selected.presetId, changed.toolGeneration));
}

bool succeeded(const p::Task& task)
{
    const auto result = task.tryResult();
    return result && result->hasValue();
}

class FakeOwner final : public p::WorkspaceSearchSkillModelPort {
public:
    explicit FakeOwner(QString liveGeneration = toolGeneration) : liveGeneration_(std::move(liveGeneration)) {}

    p::Task activate(Activation grant, Cancel token) override
    {
        if (token.isCancellationRequested())
            return pr::failedTask(pr::makeError(pr::ErrorCode::OperationCancelled, "Cancelled skill activation"));
        if (accepted_ || liveGeneration_ != toolGeneration ||
            !p::matchesWorkspaceSearchSkillActivation(grant, runId, preset(), toolGeneration))
            return pr::failedTask(pr::makeError(pr::ErrorCode::InvalidArgument, "Skill activation does not match the admitted search"));
        accepted_ = std::move(grant);
        acceptedStop_ = std::move(token);
        return pr::completedTask();
    }

    void bindTool(QString generation)
    {
        if (accepted_) retired_ = true;
        liveGeneration_ = std::move(generation);
    }

    bool generate(QString& prompt)
    {
        if (!accepted_ || retired_ || acceptedStop_.isCancellationRequested() || generations_ ||
            !p::matchesWorkspaceSearchSkillActivation(*accepted_, runId, preset(), liveGeneration_)) return false;
        ++generations_;
        prompt = accepted_->instructions;
        return true;
    }

private:
    QString liveGeneration_;
    std::optional<Activation> accepted_;
    Cancel acceptedStop_;
    bool retired_ = false;
    int generations_ = 0;
};

void fakeOwner()
{
    const auto grant = approved();
    QString prompt = "untouched";
    FakeOwner missing(QString{});
    FakeOwner changed(QStringLiteral("literal-binding.18"));
    CHECK(!succeeded(missing.activate(grant, {})) && !missing.generate(prompt) && prompt == "untouched");
    CHECK(!succeeded(changed.activate(grant, {})) && !changed.generate(prompt) && prompt == "untouched");

    pr::CancellationSource cancelled;
    cancelled.requestCancel();
    FakeOwner current;
    p::WorkspaceSearchSkillModelPort& port = current;
    CHECK(!current.generate(prompt) && prompt == "untouched");
    CHECK(!succeeded(port.activate(grant, cancelled.token())) && !current.generate(prompt) && prompt == "untouched");
    auto stale = grant;
    stale.runId += "-foreign";
    CHECK(!succeeded(port.activate(stale, {})) && !current.generate(prompt) && prompt == "untouched");
    CHECK(succeeded(port.activate(grant, {})) && !succeeded(port.activate(grant, {})));
    CHECK(current.generate(prompt) && prompt == instructions);
    prompt = "untouched";
    CHECK(!current.generate(prompt) && prompt == "untouched");

    FakeOwner replaced;
    CHECK(succeeded(replaced.activate(grant, {})));
    replaced.bindTool(QStringLiteral("literal-binding.18"));
    CHECK(!replaced.generate(prompt) && prompt == "untouched");
    replaced.bindTool(toolGeneration);
    CHECK(!replaced.generate(prompt) && prompt == "untouched");

    FakeOwner withdrawn;
    CHECK(succeeded(withdrawn.activate(grant, {})));
    withdrawn.bindTool({});
    CHECK(!withdrawn.generate(prompt) && prompt == "untouched");

    FakeOwner stoppedAfterActivation;
    pr::CancellationSource stop;
    CHECK(succeeded(stoppedAfterActivation.activate(grant, stop.token())));
    stop.requestCancel();
    CHECK(!stoppedAfterActivation.generate(prompt) && prompt == "untouched");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    try {
        const std::string_view test(argv[1]);
        if (test == "identity") identity();
        else if (test == "activation") activation();
        else if (test == "fake_owner") fakeOwner();
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
