add_library(loom_ai_session STATIC session_controller.cpp goal_connection.cpp plan_review_connection.cpp user_question_connection.cpp workflow_template_connection.cpp model_dispatch.cpp skill_route.cpp history_lane.cpp history_location.cpp preset_connection.cpp
    workspace_browser_connection.cpp workspace_media_connection.cpp workspace_review_connection.cpp reminder_controller.cpp
    scheduled_workflow_connection.cpp workflow_schedule_actions.cpp workspace_files_connection.cpp workspace_search_connection.cpp workspace_search_admission.cpp
    team_text_connection.cpp team_text_board_connection.cpp transcript.cpp summary_job.cpp summary_controller.cpp context_compaction.cpp catalog_navigation.cpp catalog_order.cpp conversation_title.cpp local_data_uninstall.cpp)
target_include_directories(loom_ai_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(loom_ai_session PUBLIC loom_ai_model loom_ai_history loom_ai_ui LoomAi::Contracts PRIVATE PluginRuntime::Qt PluginRuntime::Ui advapi32)
