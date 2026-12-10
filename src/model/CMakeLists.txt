add_library(loom_ai_model STATIC
    context_summary.cpp
    model_gateway.cpp
    reminder_proposal_request.cpp
    stream_decoder.cpp
    vllm_winhttp.cpp
)
target_include_directories(loom_ai_model PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(loom_ai_model PUBLIC cxx_std_17)
target_compile_definitions(loom_ai_model PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(loom_ai_model PUBLIC Qt5::Core PRIVATE LoomAi::Contracts winhttp advapi32)
if(MSVC)
    target_compile_options(loom_ai_model PRIVATE /utf-8)
endif()
