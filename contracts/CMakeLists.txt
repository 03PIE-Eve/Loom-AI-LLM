cmake_minimum_required(VERSION 3.21)
project(LoomAiContracts VERSION 1.13.0 LANGUAGES CXX)
include(CMakePackageConfigHelpers)
find_package(PluginRuntime 0.3.0 EXACT CONFIG REQUIRED COMPONENTS QtPluginSdk)
add_library(LoomAiContracts INTERFACE)
add_library(LoomAi::Contracts ALIAS LoomAiContracts)
set_target_properties(LoomAiContracts PROPERTIES EXPORT_NAME Contracts)
target_compile_features(LoomAiContracts INTERFACE cxx_std_17)
target_include_directories(LoomAiContracts INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(LoomAiContracts INTERFACE PluginRuntime::QtPluginSdk)
install(TARGETS LoomAiContracts EXPORT LoomAiTargets)
install(EXPORT LoomAiTargets NAMESPACE LoomAi:: DESTINATION lib/cmake/LoomAiContracts)
install(DIRECTORY include/ DESTINATION include)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LoomAiContractsConfigVersion.cmake"
    COMPATIBILITY SameMajorVersion)
install(FILES LoomAiContractsConfig.cmake "${CMAKE_CURRENT_BINARY_DIR}/LoomAiContractsConfigVersion.cmake"
    DESTINATION lib/cmake/LoomAiContracts)
