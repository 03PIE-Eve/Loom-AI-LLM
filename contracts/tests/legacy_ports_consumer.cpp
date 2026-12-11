#include <loom_ai/agent_presets.hpp>
#include <loom_ai/conversation_goal.hpp>
#include <loom_ai/delegated_review.hpp>
#include <loom_ai/skills.hpp>
#include <loom_ai/workflow_template.hpp>

#include <string_view>
#include <type_traits>

using namespace loom_ai::ports;
using Cancel = plugin_runtime::CancellationToken;

static_assert(std::string_view(agentKey) == "loom.ai.agent");
static_assert(std::string_view(agentPresetsKey) == "loom.ai.agent.presets");
static_assert(std::string_view(delegatedReviewKey) == "loom.ai.model.delegated-review");
static_assert(std::string_view(skillModelKey) == "loom.ai.model.skill");
static_assert(std::string_view(workflowStageModelKey) == "loom.ai.model.workflow-stage.v1");
static_assert(std::string_view(goalRoundKey) == "loom.ai.agent.goal-round");
static_assert(std::string_view(goalModelKey) == "loom.ai.model.goal-round");

static_assert(std::is_same_v<decltype(&AgentPort::start),
    Task (AgentPort::*)(RunInput, Delta, Update, std::shared_ptr<AgentReply>)>);
static_assert(std::is_same_v<decltype(&AgentPresetPort::start),
    Task (AgentPresetPort::*)(PresetRunInput, Delta, Update, std::shared_ptr<AgentReply>)>);
static_assert(std::is_same_v<decltype(&DelegatedReviewPort::review),
    Task (DelegatedReviewPort::*)(QString, QString, Cancel, Delta, std::shared_ptr<AgentReply>)>);
static_assert(std::is_same_v<decltype(&SkillModelPort::generateWithSkill),
    Task (SkillModelPort::*)(QString, QString, QString, Cancel, Delta, std::shared_ptr<AgentReply>)>);
static_assert(std::is_same_v<decltype(&GoalRoundPort::run),
    Task (GoalRoundPort::*)(GoalRoundId, Cancel, std::shared_ptr<GoalRoundReply>)>);
static_assert(std::is_same_v<decltype(&GoalModelPort::evaluate),
    Task (GoalModelPort::*)(GoalRoundId, Cancel, std::shared_ptr<GoalRoundReply>)>);

int main()
{
    const auto parent = QStringLiteral("8bb622ce-4716-4aa9-9da0-71f990074f9a");
    return delegatedReviewChildId(parent) ==
        "31ef3dbbee6d63b94e95abcb4a796f1a0c6b85bdbfb69992a8a35f396f982e08" ? 0 : 1;
}
