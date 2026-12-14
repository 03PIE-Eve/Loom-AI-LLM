#pragma once
#include <QString>

namespace purge {
inline constexpr auto session = "org.loom.ai.session";
inline constexpr auto ui = "org.loom.ai.ui";
inline constexpr auto files = "org.loom.ai.tool.files";
inline constexpr auto harness = "org.loom.ai.harness";
inline constexpr auto agent = "org.loom.ai.agent";
inline constexpr auto materials = "org.loom.ai.tool.materials";
inline constexpr auto question = "synthetic question";
inline constexpr auto answer = "synthetic answer";
inline QString trial;
inline int calls = 0;
inline QString agentScenario;
inline int agentCalls = 0;
bool owned(const QString& path);
}
