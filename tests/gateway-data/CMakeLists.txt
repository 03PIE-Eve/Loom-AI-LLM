if(NOT MSVC)
    message(FATAL_ERROR "Gateway cleanup isolation requires the MSVC import audit")
endif()
# The SDK result type is header-only. No plugin, runtime DLL or model library.
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")
add_executable(loom_ai_gateway_data_test main.cpp)
target_compile_features(loom_ai_gateway_data_test PRIVATE cxx_std_17)
target_compile_definitions(loom_ai_gateway_data_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
    LOOM_TEST_ROOT="${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(loom_ai_gateway_data_test PRIVATE /utf-8 /permissive-)
target_include_directories(loom_ai_gateway_data_test PRIVATE ../../src
    "$<TARGET_PROPERTY:PluginRuntime::Core,INTERFACE_INCLUDE_DIRECTORIES>")
target_link_libraries(loom_ai_gateway_data_test PRIVATE Qt5::Core)
target_link_options(loom_ai_gateway_data_test PRIVATE /NODEFAULTLIB:advapi32.lib /NODEFAULTLIB:credui.lib)
add_custom_command(TARGET loom_ai_gateway_data_test POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Qt5::Core>"
        "$<TARGET_FILE_DIR:loom_ai_gateway_data_test>" VERBATIM)
add_test(NAME loom_ai.gateway_data_isolated COMMAND "${CMAKE_COMMAND}"
    "-DLINKER=${CMAKE_LINKER}" "-DTEST=$<TARGET_FILE:loom_ai_gateway_data_test>"
    "-DQT_DLL=$<TARGET_FILE:Qt5::Core>" -P "${CMAKE_CURRENT_SOURCE_DIR}/check.cmake")
set_tests_properties(loom_ai.gateway_data_isolated PROPERTIES TIMEOUT 20)
