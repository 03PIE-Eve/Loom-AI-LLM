include(CMakeFindDependencyMacro)
find_dependency(PluginRuntime 0.3.0 EXACT CONFIG COMPONENTS QtPluginSdk)
include("${CMAKE_CURRENT_LIST_DIR}/LoomAiTargets.cmake")
