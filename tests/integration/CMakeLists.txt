cmake_minimum_required(VERSION 3.21)
project(LoomAiInstalledIntegration LANGUAGES CXX)

option(LOOM_AI_TEST_AGENT_CONTEXT "Verify installed Agent context measurement and measured generation" OFF)
option(LOOM_AI_TEST_TEAM_RETIREMENT "Verify installed team cancellation and provider retirement with released Agent 0.17" OFF)
find_package(WorkbenchHost CONFIG REQUIRED)
find_package(PluginRuntime CONFIG REQUIRED COMPONENTS Ui)
find_package(LoomAiContracts 1.33 CONFIG REQUIRED)
find_package(Qt5 5.15.2 EXACT CONFIG REQUIRED COMPONENTS Widgets)
include(CTest)

set(LOOM_AI_TEST_RUNTIME "" CACHE PATH "Loom release directory with system bundles and runtime DLLs")
set(LOOM_AI_TEST_MODULE_BUILD "" CACHE PATH "Loom Release build directory containing src/module private host libraries")
option(LOOM_AI_TEST_LIVE_VLLM "Run installed chat, tools, planning, and context summary cases using local vLLM" OFF)
option(LOOM_AI_TEST_AUTO_COMPACTION "Verify automatic direct-chat compaction against an isolated 4K endpoint" OFF)
option(LOOM_AI_TEST_AUTO_TITLE "Verify first-turn local model titles in an installed standalone LLM" OFF)
option(LOOM_AI_TEST_INDEXED_HISTORY_SEARCH "Verify optional local history indexing in an installed standalone LLM" OFF)
option(LOOM_AI_TEST_SESSION_CATALOG "Verify session catalog views in an installed standalone LLM" OFF)
option(LOOM_AI_TEST_SESSION_ORDER "Verify recent and manual session ordering in an installed standalone LLM" OFF)
option(LOOM_AI_TEST_REPORT_PDF "Verify local report PDF export in an installed standalone LLM" OFF)
option(LOOM_AI_TEST_DIAGNOSTIC_CODES "Verify run diagnostic codes and the installed host output archive" OFF)
option(LOOM_AI_TEST_PLAN_REVIEW "Verify installed LLM and Agent plan review across cold starts" OFF)
option(LOOM_AI_TEST_USER_QUESTION "Verify installed LLM and released Agent user questions across cold starts" OFF)
option(LOOM_AI_TEST_TEAM_TEXT "Verify installed LLM text team admission and released parallel Agent" OFF)
option(LOOM_AI_TEST_TEAM_PROGRESS "Verify installed live team navigation against released Agent 0.18.0" OFF)
set(LOOM_AI_TEST_TEAM_RESULTS_PRIOR_LLM "" CACHE FILEPATH "Released LLM 0.46.0 package for cold team result upgrade tests")
set(LOOM_AI_TEST_TEAM_RESULTS_PRIOR_AGENT "" CACHE FILEPATH "Released Agent 0.17.0 package without the live team state service")
option(LOOM_AI_TEST_WORKFLOW_TEMPLATE "Verify a manual workflow with the installed LLM and released Agent" OFF)
option(LOOM_AI_TEST_WORKFLOW_TEMPLATE_SCHEDULE "Verify scheduled workflows with the installed LLM and released Agent and Harness" OFF)
option(LOOM_AI_TEST_DIRECTORY_REFERENCE "Verify composer directory references with installed LLM and Files packages" OFF)
option(LOOM_AI_TEST_DELEGATED_REVIEW "Verify installed delegated-review providers and cold report recovery" OFF)
option(LOOM_AI_TEST_SKILLS "Verify installed Wuwe skills, command activation and current-text model scope" OFF)
option(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL "Verify installed explicit workspace review skill and legacy fallback with a synthetic model" OFF)
option(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_LIVE "Verify installed literal search skill against local vLLM" OFF)
set(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_PRIOR_AGENT "" CACHE FILEPATH "Optional published Agent package without the workspace search skill")
option(LOOM_AI_TEST_SKILL_ROUTING "Verify live model skill selection, activation and direct responses" OFF)
option(LOOM_AI_TEST_FILE_SEARCH "Verify file search and preview after upgrading the installed Files plugin" OFF)
option(LOOM_AI_TEST_WORKSPACE_REVIEW "Verify opt-in local turn changes against an installed Files provider" OFF)
option(LOOM_AI_TEST_MEDIA_PREVIEW "Verify local image, PDF and Markdown preview without model uploads" OFF)
option(LOOM_AI_TEST_IMAGE_ATTACHMENT "Verify approved single-image input in an installed standalone LLM" OFF)
option(LOOM_AI_TEST_HISTORY_IMAGE_REUSE "Verify approved reuse of an installed LLM's historical image snapshot" OFF)
option(LOOM_AI_TEST_GOAL_ROUNDS "Verify installed Wuwe work rounds and cold recovery with local vLLM" OFF)
option(LOOM_AI_TEST_GOAL_CONTROL "Verify scoped goal tools and cold resume against a synthetic model" OFF)
option(LOOM_AI_TEST_GOAL_CONTROL_LIVE "Verify scoped goal tools and cold resume against local vLLM" OFF)
option(LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH "Verify installed goal search approval, revocation and cold resume with a synthetic model" OFF)
option(LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH_LIVE "Verify installed goal search and original provider calls with local vLLM" OFF)
option(LOOM_AI_TEST_AGENT_WORKSPACE_SEARCH "Verify installed Wuwe workspace search and scoped local vLLM tool traffic" OFF)
option(LOOM_AI_TEST_AGENT_WORKSPACE_QUERY "Verify installed Wuwe path and regex tools and their scoped local vLLM traffic" OFF)
option(LOOM_AI_TEST_AGENT_WORKSPACE_READ "Verify installed same-Run search and separately approved file reads" OFF)
option(LOOM_AI_TEST_READ_ARTIFACT_REUSE "Verify an installed Agent's retained full read and a second-turn approved selection" OFF)
option(LOOM_AI_TEST_AGENT_WORKSPACE_ARTIFACT "Verify installed local full results and legacy Harness fallback" OFF)
set(LOOM_AI_TEST_ARTIFACT_PRIOR_HARNESS "" CACHE FILEPATH "Harness 0.7.0 without the full workspace result service")
option(LOOM_AI_TEST_WORKSPACE_QUERY "Verify installed glob and regex queries with a legacy Files upgrade" OFF)
set(LOOM_AI_TEST_QUERY_PRIOR_FILES "" CACHE FILEPATH "Earlier Files package without pattern queries")
set(LOOM_AI_TEST_LITERAL_SEARCH_FILES "" CACHE FILEPATH "Files package for testing literal-only Agent search")
set(LOOM_AI_TEST_SEARCH_PRIOR_HARNESS "" CACHE FILEPATH "Earlier Harness package without the workspace search tool")
set(LOOM_AI_TEST_GOAL_PRIOR_AGENT "" CACHE FILEPATH "Earlier Agent package without conversation goal work rounds")
set(LOOM_AI_TEST_GOAL_LEGACY_AGENT "" CACHE FILEPATH "Optional Agent package with work rounds but without goal control")
set(LOOM_AI_TEST_MEDIA_PRIOR_FILES "" CACHE FILEPATH "Earlier Files package without binary media preview")
set(LOOM_AI_TEST_REVIEW_PRIOR_FILES "" CACHE FILEPATH "Earlier Files package with search but without turn review")
option(LOOM_AI_TEST_REMINDERS "Verify durable scoped conversation reminders without model calls" OFF)
option(LOOM_AI_TEST_REMINDER_MANAGEMENT "Verify approved model proposals against the installed reminder store" OFF)
set(LOOM_AI_TEST_REMINDER_PRIOR_AGENT "" CACHE FILEPATH "Optional earlier Agent package without the reminder proposal service")
set(LOOM_AI_TEST_REMINDER_PRIOR_HARNESS "" CACHE FILEPATH "Optional earlier Harness package without reminder management")
option(LOOM_AI_TEST_SCHEDULED_WORKFLOW "Verify a single authorized, headless summary with local vLLM" OFF)
option(LOOM_AI_TEST_RECURRING_WORKFLOW "Verify two authorized UTC Cron summaries across installed host restarts" OFF)
option(LOOM_AI_TEST_CALENDAR "Verify installed calendar rules, delivery and previous Harness compatibility" OFF)
set(LOOM_AI_TEST_PRIOR_HARNESS "" CACHE FILEPATH "Previous Harness package with fixed-interval reminders")
set(LOOM_AI_TEST_FILES "" CACHE FILEPATH "Optional installed Files package for the local workspace browser")
set(LOOM_AI_TEST_PRIOR_FILES "" CACHE FILEPATH "Earlier Files package providing workspace browsing")
foreach(role IN ITEMS LLM AGENT HARNESS MATERIALS)
    set(LOOM_AI_TEST_${role} "" CACHE FILEPATH "Installed integration input for ${role}")
endforeach()

foreach(module_lib IN ITEMS qt native requests abi)
    find_library(LOOM_AI_MODULE_${module_lib} NAMES plugin_runtime_module_${module_lib}
        PATHS "${LOOM_AI_TEST_MODULE_BUILD}/src/module" NO_DEFAULT_PATH REQUIRED)
endforeach()

add_executable(loom_ai_installed_test installed_ai.cpp installed_host.cpp installed_chat.cpp installed_files.cpp installed_skills.cpp installed_reminders.cpp installed_calendar.cpp installed_workspace_review.cpp installed_media.cpp installed_images.cpp installed_goals.cpp installed_workspace_search.cpp installed_workspace_query.cpp installed_read.cpp installed_auto_compaction.cpp installed_auto_title.cpp installed_indexed_history.cpp installed_session_catalog.cpp)
target_sources(loom_ai_installed_test PRIVATE installed_session_order.cpp installed_directory_reference.cpp installed_report_pdf.cpp)
target_sources(loom_ai_installed_test PRIVATE installed_diagnostic_codes.cpp)
target_sources(loom_ai_installed_test PRIVATE installed_plan_review.cpp installed_user_question.cpp installed_workflow_template.cpp)
target_sources(loom_ai_installed_test PRIVATE installed_team_text.cpp)
if(LOOM_AI_TEST_TEAM_RETIREMENT)
    target_compile_definitions(loom_ai_installed_test PRIVATE LOOM_AI_TEST_TEAM_RETIREMENT)
endif()
if(LOOM_AI_TEST_AGENT_CONTEXT)
    target_sources(loom_ai_installed_test PRIVATE installed_agent_context.cpp)
    target_compile_definitions(loom_ai_installed_test PRIVATE LOOM_AI_TEST_AGENT_CONTEXT)
endif()
target_compile_features(loom_ai_installed_test PRIVATE cxx_std_17)
target_compile_options(loom_ai_installed_test PRIVATE /utf-8 /permissive-)
target_link_libraries(loom_ai_installed_test PRIVATE
    LoomAi::Contracts PluginRuntime::Qt PluginRuntime::Ui Qt5::Widgets WorkbenchHost::ExtensionPackage WorkbenchHost::ConfigKernel
    WorkbenchHost::ConfigSession WorkbenchHost::ConfigStoreQt
    "${LOOM_AI_MODULE_qt}" "${LOOM_AI_MODULE_native}" "${LOOM_AI_MODULE_requests}" "${LOOM_AI_MODULE_abi}")

if(BUILD_TESTING)
    if(LOOM_AI_TEST_AGENT_WORKSPACE_ARTIFACT AND NOT LOOM_AI_TEST_LIVE_VLLM)
        message(FATAL_ERROR "Agent workspace artifact requires LOOM_AI_TEST_LIVE_VLLM")
    endif()
    if(LOOM_AI_TEST_AGENT_WORKSPACE_READ AND NOT LOOM_AI_TEST_LIVE_VLLM)
        message(FATAL_ERROR "Agent workspace read requires LOOM_AI_TEST_LIVE_VLLM")
    endif()
    if(LOOM_AI_TEST_AGENT_WORKSPACE_QUERY AND NOT LOOM_AI_TEST_LIVE_VLLM)
        message(FATAL_ERROR "Agent workspace query requires LOOM_AI_TEST_LIVE_VLLM")
    endif()
    set(installed_inputs
        "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}"
        "${LOOM_AI_TEST_HARNESS}" "${LOOM_AI_TEST_MATERIALS}" "${CMAKE_BINARY_DIR}/artifacts")
    add_test(NAME ai.installed_four_packages COMMAND loom_ai_installed_test ${installed_inputs})
    set_tests_properties(ai.installed_four_packages PROPERTIES TIMEOUT 100)
    add_test(NAME ai.installed_default_history COMMAND loom_ai_installed_test
        "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts" default-history)
    set_tests_properties(ai.installed_default_history PROPERTIES TIMEOUT 150)
    set(LOOM_AI_TEST_PRIOR_PACKAGES "" CACHE PATH "Earlier LLM, Agent and Harness packages for in-place upgrade testing")
    if(LOOM_AI_TEST_PRIOR_PACKAGES)
        add_test(NAME ai.installed_package_upgrade COMMAND "${CMAKE_COMMAND}" -E env
            "LOOM_AI_TEST_PRIOR_PACKAGES=${LOOM_AI_TEST_PRIOR_PACKAGES}"
            $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs} upgrade)
        set_tests_properties(ai.installed_package_upgrade PROPERTIES TIMEOUT 120)
    endif()
    if(LOOM_AI_TEST_LIVE_VLLM OR LOOM_AI_TEST_REMINDERS OR LOOM_AI_TEST_CALENDAR OR LOOM_AI_TEST_WORKSPACE_QUERY OR
       LOOM_AI_TEST_SCHEDULED_WORKFLOW OR LOOM_AI_TEST_RECURRING_WORKFLOW OR LOOM_AI_TEST_IMAGE_ATTACHMENT OR LOOM_AI_TEST_HISTORY_IMAGE_REUSE OR
       LOOM_AI_TEST_REMINDER_MANAGEMENT OR LOOM_AI_TEST_AUTO_COMPACTION OR LOOM_AI_TEST_AUTO_TITLE OR
       LOOM_AI_TEST_INDEXED_HISTORY_SEARCH OR LOOM_AI_TEST_SESSION_CATALOG OR LOOM_AI_TEST_SESSION_ORDER OR
       LOOM_AI_TEST_DIRECTORY_REFERENCE OR LOOM_AI_TEST_AGENT_CONTEXT OR LOOM_AI_TEST_READ_ARTIFACT_REUSE OR
        LOOM_AI_TEST_REPORT_PDF OR LOOM_AI_TEST_DIAGNOSTIC_CODES OR LOOM_AI_TEST_PLAN_REVIEW OR LOOM_AI_TEST_USER_QUESTION OR
        LOOM_AI_TEST_WORKFLOW_TEMPLATE OR LOOM_AI_TEST_TEAM_TEXT OR LOOM_AI_TEST_TEAM_RETIREMENT OR LOOM_AI_TEST_TEAM_PROGRESS OR
        LOOM_AI_TEST_TEAM_RESULTS_PRIOR_LLM OR LOOM_AI_TEST_GOAL_CONTROL OR LOOM_AI_TEST_GOAL_CONTROL_LIVE OR
        LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH OR LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH_LIVE OR
        LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL OR LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_LIVE)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    endif()
    if((LOOM_AI_TEST_GOAL_CONTROL OR LOOM_AI_TEST_GOAL_CONTROL_LIVE) AND NOT EXISTS "${LOOM_AI_TEST_AGENT}")
        message(FATAL_ERROR "Installed goal control acceptance requires LOOM_AI_TEST_AGENT")
    endif()
    if(LOOM_AI_TEST_GOAL_CONTROL)
        add_test(NAME ai.installed_goal_control COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/goal_control_wire.py" synthetic $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_goal_control PROPERTIES TIMEOUT 85)
    endif()
    if(LOOM_AI_TEST_GOAL_CONTROL_LIVE)
        add_test(NAME ai.installed_goal_control_vllm COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/goal_control_wire.py" live $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_goal_control_vllm PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 300)
    endif()
    if(LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH OR LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH_LIVE)
        foreach(role IN ITEMS LLM AGENT HARNESS FILES)
            if(NOT EXISTS "${LOOM_AI_TEST_${role}}")
                message(FATAL_ERROR "Installed goal workspace search requires LOOM_AI_TEST_${role}")
            endif()
        endforeach()
    endif()
    if(LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH)
        add_test(NAME ai.installed_goal_workspace_search COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/goal_workspace_search_wire.py" synthetic "${LOOM_AI_TEST_FILES}"
            $<TARGET_FILE:loom_ai_installed_test> "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}"
            "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_goal_workspace_search PROPERTIES LABELS synthetic TIMEOUT 180)
    endif()
    if(LOOM_AI_TEST_GOAL_WORKSPACE_SEARCH_LIVE)
        add_test(NAME ai.installed_goal_workspace_search_vllm COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/goal_workspace_search_wire.py" live "${LOOM_AI_TEST_FILES}"
            $<TARGET_FILE:loom_ai_installed_test> "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}"
            "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_goal_workspace_search_vllm PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 360)
    endif()
    if(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL OR LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_LIVE)
        foreach(role IN ITEMS LLM AGENT HARNESS FILES)
            if(NOT EXISTS "${LOOM_AI_TEST_${role}}")
                message(FATAL_ERROR "Installed workspace search skill requires LOOM_AI_TEST_${role}")
            endif()
        endforeach()
    endif()
    if(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL)
        if(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_PRIOR_AGENT AND NOT EXISTS "${LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_PRIOR_AGENT}")
            message(FATAL_ERROR "LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_PRIOR_AGENT must point to an Agent package")
        endif()
        add_test(NAME ai.installed_workspace_search_skill COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/workspace_search_skill_wire.py" synthetic "${LOOM_AI_TEST_FILES}"
            "${LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_PRIOR_AGENT}" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_workspace_search_skill PROPERTIES LABELS synthetic TIMEOUT 230)
    endif()
    if(LOOM_AI_TEST_WORKSPACE_SEARCH_SKILL_LIVE)
        add_test(NAME ai.installed_workspace_search_skill_vllm COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/workspace_search_skill_wire.py" live "${LOOM_AI_TEST_FILES}" "" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_workspace_search_skill_vllm PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 210)
    endif()
    if(LOOM_AI_TEST_AUTO_COMPACTION)
        add_test(NAME ai.installed_auto_compaction COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/auto_compaction_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_auto_compaction PROPERTIES TIMEOUT 300 RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_AUTO_TITLE)
        add_test(NAME ai.installed_auto_title COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/auto_title_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_auto_title PROPERTIES TIMEOUT 260 RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_INDEXED_HISTORY_SEARCH)
        add_test(NAME ai.installed_indexed_history_search COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/indexed_history.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_indexed_history_search PROPERTIES TIMEOUT 165)
    endif()
    if(LOOM_AI_TEST_SESSION_CATALOG)
        add_test(NAME ai.installed_session_catalog COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/session_catalog.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_session_catalog PROPERTIES TIMEOUT 165)
    endif()
    if(LOOM_AI_TEST_SESSION_ORDER)
        add_test(NAME ai.installed_session_order COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/session_order.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_session_order PROPERTIES TIMEOUT 180)
    endif()
    if(LOOM_AI_TEST_REPORT_PDF)
        add_test(NAME ai.installed_report_pdf COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/report_pdf.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        # Exercise the same system font discovery as the installed Windows desktop.
        set_tests_properties(ai.installed_report_pdf PROPERTIES TIMEOUT 145 ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    if(LOOM_AI_TEST_DIAGNOSTIC_CODES)
        add_test(NAME ai.installed_diagnostic_codes COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/diagnostic_codes.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_diagnostic_codes PROPERTIES TIMEOUT 170 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_PLAN_REVIEW)
        if(NOT EXISTS "${LOOM_AI_TEST_AGENT}")
            message(FATAL_ERROR "Plan review acceptance requires LOOM_AI_TEST_AGENT")
        endif()
        add_test(NAME ai.installed_plan_review COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/plan_review_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_plan_review PROPERTIES TIMEOUT 170 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_USER_QUESTION)
        if(NOT EXISTS "${LOOM_AI_TEST_AGENT}")
            message(FATAL_ERROR "User question acceptance requires the released Agent package")
        endif()
        add_test(NAME ai.installed_user_question COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/user_question_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_user_question PROPERTIES TIMEOUT 210 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_TEAM_TEXT)
        if(NOT EXISTS "${LOOM_AI_TEST_AGENT}")
            message(FATAL_ERROR "Text team acceptance requires the released Agent 0.16.0 package")
        endif()
        add_test(NAME ai.installed_team_text COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/team_text_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_team_text PROPERTIES TIMEOUT 220 ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_TEAM_RETIREMENT)
        if(NOT EXISTS "${LOOM_AI_TEST_AGENT}")
            message(FATAL_ERROR "Team retirement acceptance requires the released Agent 0.17.0 package")
        endif()
        add_test(NAME ai.installed_team_retirement COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/team_text_retirement_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_team_retirement PROPERTIES TIMEOUT 240 ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_TEAM_PROGRESS)
        if(NOT EXISTS "${LOOM_AI_TEST_LLM}" OR NOT EXISTS "${LOOM_AI_TEST_AGENT}")
            message(FATAL_ERROR "Team progress acceptance requires the LLM candidate and released Agent 0.18.0 package")
        endif()
        add_test(NAME ai.installed_team_progress COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/team_text_wire.py" --progress $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_team_progress PROPERTIES TIMEOUT 190 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_TEAM_RESULTS_PRIOR_LLM)
        if(NOT EXISTS "${LOOM_AI_TEST_TEAM_RESULTS_PRIOR_LLM}" OR NOT EXISTS "${LOOM_AI_TEST_TEAM_RESULTS_PRIOR_AGENT}")
            message(FATAL_ERROR "Team result upgrade acceptance requires released LLM 0.46.0 and Agent 0.17.0 packages")
        endif()
        add_test(NAME ai.installed_team_results_upgrade COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/team_text_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_TEAM_RESULTS_PRIOR_AGENT}" "" ""
            "${CMAKE_BINARY_DIR}/artifacts" "${LOOM_AI_TEST_TEAM_RESULTS_PRIOR_LLM}")
        set_tests_properties(ai.installed_team_results_upgrade PROPERTIES TIMEOUT 270 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_WORKFLOW_TEMPLATE)
        if(NOT EXISTS "${LOOM_AI_TEST_AGENT}")
            message(FATAL_ERROR "Workflow template acceptance requires the released Agent package")
        endif()
        add_test(NAME ai.installed_workflow_template COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/workflow_template_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_workflow_template PROPERTIES TIMEOUT 310 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_WORKFLOW_TEMPLATE_SCHEDULE)
        if(NOT EXISTS "${LOOM_AI_TEST_AGENT}" OR NOT EXISTS "${LOOM_AI_TEST_HARNESS}")
            message(FATAL_ERROR "Scheduled template acceptance requires the released Agent and Harness packages")
        endif()
        add_test(NAME ai.installed_workflow_template_schedule COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/workflow_template_schedule_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}" "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_workflow_template_schedule PROPERTIES TIMEOUT 240 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    if(LOOM_AI_TEST_DIRECTORY_REFERENCE)
        if(NOT EXISTS "${LOOM_AI_TEST_FILES}")
            message(FATAL_ERROR "Directory reference acceptance requires LOOM_AI_TEST_FILES")
        endif()
        add_test(NAME ai.installed_directory_reference COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/directory_reference_wire.py" "${LOOM_AI_TEST_FILES}"
            $<TARGET_FILE:loom_ai_installed_test> "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}"
            "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_directory_reference PROPERTIES TIMEOUT 135)
    endif()
    if(LOOM_AI_TEST_AGENT_CONTEXT)
        if(NOT EXISTS "${LOOM_AI_TEST_MATERIALS}")
            message(FATAL_ERROR "Agent context acceptance requires LOOM_AI_TEST_MATERIALS")
        endif()
        add_test(NAME ai.installed_agent_context COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/agent_context_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "${LOOM_AI_TEST_MATERIALS}"
            "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_agent_context PROPERTIES TIMEOUT 120)
    endif()
    if(LOOM_AI_TEST_IMAGE_ATTACHMENT)
        add_test(NAME ai.installed_image_attachment COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/image_attachment_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_image_attachment PROPERTIES TIMEOUT 210 RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_HISTORY_IMAGE_REUSE)
        add_test(NAME ai.installed_history_image_reuse COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/history_image_reuse_wire.py" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "" "" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_history_image_reuse PROPERTIES TIMEOUT 375 RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_READ_ARTIFACT_REUSE)
        if(NOT EXISTS "${LOOM_AI_TEST_FILES}" OR NOT EXISTS "${LOOM_AI_TEST_AGENT}" OR NOT EXISTS "${LOOM_AI_TEST_HARNESS}")
            message(FATAL_ERROR "Retained workspace read acceptance requires Agent, Harness, and Files packages")
        endif()
        add_test(NAME ai.installed_read_artifact_reuse COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/read_artifact_reuse_wire.py" "${LOOM_AI_TEST_FILES}"
            $<TARGET_FILE:loom_ai_installed_test> "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}"
            "${LOOM_AI_TEST_AGENT}" "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_read_artifact_reuse PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 410)
    endif()
    if(LOOM_AI_TEST_WORKSPACE_QUERY)
        if(NOT EXISTS "${LOOM_AI_TEST_FILES}" OR NOT EXISTS "${LOOM_AI_TEST_QUERY_PRIOR_FILES}")
            message(FATAL_ERROR "Workspace query needs LOOM_AI_TEST_FILES and LOOM_AI_TEST_QUERY_PRIOR_FILES")
        endif()
        add_test(NAME ai.installed_workspace_query COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/workspace_query_wire.py" "${LOOM_AI_TEST_FILES}" "${LOOM_AI_TEST_QUERY_PRIOR_FILES}"
            $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
        set_tests_properties(ai.installed_workspace_query PROPERTIES TIMEOUT 140)
    endif()
    if(LOOM_AI_TEST_REMINDERS)
        add_test(NAME ai.installed_reminders COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reminder_delivery.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
        set_tests_properties(ai.installed_reminders PROPERTIES TIMEOUT 150)
    endif()
    if(LOOM_AI_TEST_REMINDER_MANAGEMENT)
        add_test(NAME ai.installed_reminder_management COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/reminder_management_wire.py" "${LOOM_AI_TEST_REMINDER_PRIOR_AGENT}"
            "${LOOM_AI_TEST_REMINDER_PRIOR_HARNESS}" $<TARGET_FILE:loom_ai_installed_test>
            "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${LOOM_AI_TEST_AGENT}"
            "${LOOM_AI_TEST_HARNESS}" "" "${CMAKE_BINARY_DIR}/artifacts")
        set_tests_properties(ai.installed_reminder_management PROPERTIES TIMEOUT 320 RESOURCE_LOCK loom_ai_local_model)
    endif()
    if(LOOM_AI_TEST_SCHEDULED_WORKFLOW)
        add_test(NAME ai.installed_scheduled_workflow COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/scheduled_workflow_wire.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
        set_tests_properties(ai.installed_scheduled_workflow PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 200)
    endif()
    if(LOOM_AI_TEST_RECURRING_WORKFLOW)
        add_test(NAME ai.installed_recurring_workflow COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/recurring_workflow_wire.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
        set_tests_properties(ai.installed_recurring_workflow PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 360)
    endif()
    if(LOOM_AI_TEST_CALENDAR)
        if(NOT EXISTS "${LOOM_AI_TEST_PRIOR_HARNESS}")
            message(FATAL_ERROR "Calendar acceptance needs LOOM_AI_TEST_PRIOR_HARNESS")
        endif()
        add_test(NAME ai.installed_calendar COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/calendar_delivery.py" "${LOOM_AI_TEST_PRIOR_HARNESS}"
            $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
        set_tests_properties(ai.installed_calendar PROPERTIES TIMEOUT 220)
    endif()
    if(LOOM_AI_TEST_LIVE_VLLM)
        add_test(NAME ai.installed_llm_vllm COMMAND loom_ai_installed_test ${installed_inputs} live)
        add_test(NAME ai.installed_four_packages_vllm_tool COMMAND loom_ai_installed_test ${installed_inputs} live-tool)
        add_test(NAME ai.installed_four_packages_vllm_plan COMMAND loom_ai_installed_test ${installed_inputs} live-plan)
        add_test(NAME ai.installed_llm_vllm_summary COMMAND loom_ai_installed_test ${installed_inputs} live-summary)
        add_test(NAME ai.installed_llm_vllm_catalog COMMAND loom_ai_installed_test ${installed_inputs} live-catalog)
        add_test(NAME ai.installed_workflow_vllm COMMAND loom_ai_installed_test ${installed_inputs} live-workflow)
        add_test(NAME ai.installed_workflow_recovery COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/workflow_recovery.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
        set_tests_properties(ai.installed_workflow_recovery PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 240)
        if(LOOM_AI_TEST_FILES)
            add_test(NAME ai.installed_workspace_files COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/files_wire.py" "${LOOM_AI_TEST_FILES}"
                $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_workspace_files PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 200)
        endif()
        if(LOOM_AI_TEST_DELEGATED_REVIEW)
            add_test(NAME ai.installed_delegated_review COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/delegation_wire.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_delegated_review PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 200)
        endif()
        if(LOOM_AI_TEST_SKILLS)
            add_test(NAME ai.installed_skills COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/skills_wire.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_skills PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 240)
        endif()
        if(LOOM_AI_TEST_SKILL_ROUTING)
            add_test(NAME ai.installed_skill_routing COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/skill_routing_wire.py" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_skill_routing PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 220)
        endif()
        if(LOOM_AI_TEST_FILE_SEARCH)
            if(NOT LOOM_AI_TEST_FILES OR NOT LOOM_AI_TEST_PRIOR_FILES)
                message(FATAL_ERROR "File search acceptance needs LOOM_AI_TEST_FILES and LOOM_AI_TEST_PRIOR_FILES")
            endif()
            add_test(NAME ai.installed_file_search COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/file_search_wire.py" "${LOOM_AI_TEST_FILES}" "${LOOM_AI_TEST_PRIOR_FILES}"
                $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_file_search PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 180)
        endif()
        if(LOOM_AI_TEST_WORKSPACE_REVIEW)
            if(NOT EXISTS "${LOOM_AI_TEST_FILES}" OR NOT EXISTS "${LOOM_AI_TEST_REVIEW_PRIOR_FILES}")
                message(FATAL_ERROR "Workspace review needs LOOM_AI_TEST_FILES and LOOM_AI_TEST_REVIEW_PRIOR_FILES")
            endif()
            add_test(NAME ai.installed_workspace_review COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/workspace_review_wire.py" "${LOOM_AI_TEST_FILES}" "${LOOM_AI_TEST_REVIEW_PRIOR_FILES}"
                $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_workspace_review PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 200)
        endif()
        if(LOOM_AI_TEST_MEDIA_PREVIEW)
            if(NOT EXISTS "${LOOM_AI_TEST_FILES}" OR NOT EXISTS "${LOOM_AI_TEST_MEDIA_PRIOR_FILES}")
                message(FATAL_ERROR "Media preview needs LOOM_AI_TEST_FILES and LOOM_AI_TEST_MEDIA_PRIOR_FILES")
            endif()
            add_test(NAME ai.installed_media_preview COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/media_preview_wire.py" "${LOOM_AI_TEST_FILES}" "${LOOM_AI_TEST_MEDIA_PRIOR_FILES}"
                $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_media_preview PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 180)
        endif()
        if(LOOM_AI_TEST_GOAL_ROUNDS)
            if(NOT EXISTS "${LOOM_AI_TEST_GOAL_PRIOR_AGENT}")
                message(FATAL_ERROR "Goal acceptance needs LOOM_AI_TEST_GOAL_PRIOR_AGENT")
            endif()
            set(goal_round_agent "${LOOM_AI_TEST_AGENT}")
            if(LOOM_AI_TEST_GOAL_LEGACY_AGENT)
                if(NOT EXISTS "${LOOM_AI_TEST_GOAL_LEGACY_AGENT}")
                    message(FATAL_ERROR "LOOM_AI_TEST_GOAL_LEGACY_AGENT must point to an Agent package")
                endif()
                set(goal_round_agent "${LOOM_AI_TEST_GOAL_LEGACY_AGENT}")
            endif()
            add_test(NAME ai.installed_goal_rounds COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/goal_rounds_wire.py" "${LOOM_AI_TEST_GOAL_PRIOR_AGENT}"
                $<TARGET_FILE:loom_ai_installed_test> "${LOOM_AI_TEST_RUNTIME}" "${LOOM_AI_TEST_LLM}" "${goal_round_agent}"
                "" "" "${CMAKE_BINARY_DIR}/artifacts")
            set_tests_properties(ai.installed_goal_rounds PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 340)
        endif()
        if(LOOM_AI_TEST_AGENT_WORKSPACE_SEARCH)
            set(literal_search_files "${LOOM_AI_TEST_FILES}")
            if(LOOM_AI_TEST_LITERAL_SEARCH_FILES)
                set(literal_search_files "${LOOM_AI_TEST_LITERAL_SEARCH_FILES}")
            endif()
            if(NOT EXISTS "${literal_search_files}" OR NOT EXISTS "${LOOM_AI_TEST_SEARCH_PRIOR_HARNESS}")
                message(FATAL_ERROR "Agent workspace search needs a Files package and LOOM_AI_TEST_SEARCH_PRIOR_HARNESS")
            endif()
            add_test(NAME ai.installed_agent_workspace_search COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/agent_workspace_search_wire.py" "${literal_search_files}"
                "${LOOM_AI_TEST_SEARCH_PRIOR_HARNESS}" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_agent_workspace_search PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 345)
        endif()
        if(LOOM_AI_TEST_AGENT_WORKSPACE_QUERY)
            if(NOT EXISTS "${LOOM_AI_TEST_FILES}")
                message(FATAL_ERROR "Agent workspace query needs LOOM_AI_TEST_FILES")
            endif()
            add_test(NAME ai.installed_agent_workspace_query COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/agent_workspace_query_wire.py" "${LOOM_AI_TEST_FILES}"
                $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_agent_workspace_query PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 420)
        endif()
        if(LOOM_AI_TEST_AGENT_WORKSPACE_READ)
            if(NOT EXISTS "${LOOM_AI_TEST_FILES}")
                message(FATAL_ERROR "Agent workspace read needs LOOM_AI_TEST_FILES")
            endif()
            add_test(NAME ai.installed_agent_workspace_read COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/agent_workspace_read_wire.py" "${LOOM_AI_TEST_FILES}"
                $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_agent_workspace_read PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 340)
        endif()
        if(LOOM_AI_TEST_AGENT_WORKSPACE_ARTIFACT)
            if(NOT EXISTS "${LOOM_AI_TEST_FILES}" OR NOT EXISTS "${LOOM_AI_TEST_ARTIFACT_PRIOR_HARNESS}")
                message(FATAL_ERROR "Agent workspace artifact needs Files and LOOM_AI_TEST_ARTIFACT_PRIOR_HARNESS")
            endif()
            add_test(NAME ai.installed_agent_workspace_artifact COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/agent_workspace_artifact_wire.py" "${LOOM_AI_TEST_FILES}"
                "${LOOM_AI_TEST_ARTIFACT_PRIOR_HARNESS}" $<TARGET_FILE:loom_ai_installed_test> ${installed_inputs})
            set_tests_properties(ai.installed_agent_workspace_artifact PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 470)
        endif()
        set_tests_properties(ai.installed_llm_vllm ai.installed_llm_vllm_catalog ai.installed_four_packages_vllm_tool
            ai.installed_four_packages_vllm_plan ai.installed_llm_vllm_summary ai.installed_workflow_vllm
            PROPERTIES LABELS live RESOURCE_LOCK loom_ai_local_model TIMEOUT 115)
    endif()
endif()
