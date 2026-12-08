# Shares LOOM_AI_LIVE_VLLM_TESTS with the separate workbench-flow test.
add_executable(loom_ai_vllm_live_tests EXCLUDE_FROM_ALL vllm_live.cpp)
target_link_libraries(loom_ai_vllm_live_tests PRIVATE loom_ai_model)
if(LOOM_AI_LIVE_VLLM_TESTS)
    set_target_properties(loom_ai_vllm_live_tests PROPERTIES EXCLUDE_FROM_ALL FALSE)
    add_test(NAME wire.vllm_live COMMAND loom_ai_vllm_live_tests)
    set_tests_properties(wire.vllm_live PROPERTIES LABELS live TIMEOUT 180)
endif()
