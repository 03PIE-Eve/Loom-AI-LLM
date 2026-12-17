option(LOOM_AI_TEST_AGENT_PURGE "Exercise Agent workflow and question cleanup using synthetic material" OFF)
set(LOOM_AI_TEST_PURGE_INPUT "" CACHE PATH "Isolated, pre-reviewed test inputs containing runtime/ and packages/")
if(NOT EXISTS "${LOOM_AI_TEST_PURGE_INPUT}/runtime/system/workspace-extensions/module.json" OR
   NOT EXISTS "${LOOM_AI_TEST_PURGE_INPUT}/runtime/system/desktop/module.json")
    message(FATAL_ERROR "Installed purge testing requires a separate, local LOOM_AI_TEST_PURGE_INPUT")
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/trials")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/purge_inputs.hpp"
    "#pragma once\n#define PURGE_ROOT \"${LOOM_AI_TEST_PURGE_INPUT}\"\n#define PURGE_TRIALS \"${CMAKE_CURRENT_BINARY_DIR}/trials\"\n")
set(purge_packages session ui tool_files harness)
if(LOOM_AI_TEST_AGENT_PURGE)
    list(APPEND purge_packages agent tool_materials)
endif()
foreach(item IN LISTS purge_packages)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${LOOM_AI_TEST_PURGE_INPUT}/packages/loom_ai_${item}.pluginpkg")
    file(SHA256 "${LOOM_AI_TEST_PURGE_INPUT}/packages/loom_ai_${item}.pluginpkg" digest)
    file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/purge_inputs.hpp" "#define PURGE_${item} \"${digest}\"\n")
endforeach()
add_executable(loom_ai_installed_purge purge_cases.cpp purge_fixture.cpp ../installed_host.cpp)
set_property(SOURCE purge_cases.cpp purge_fixture.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_BINARY_DIR}/purge_inputs.hpp")
target_compile_definitions(loom_ai_installed_purge PRIVATE LOOM_AI_TEST_PORT=1 LOOM_AI_TEST_PURGE
    LOOM_AI_TEST_AGENT_PURGE=$<BOOL:${LOOM_AI_TEST_AGENT_PURGE}>)
target_include_directories(loom_ai_installed_purge PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(loom_ai_installed_purge PRIVATE loom_installed_test_host)
add_test(NAME start.installed_purge COMMAND loom_ai_installed_purge)
set_tests_properties(start.installed_purge PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
