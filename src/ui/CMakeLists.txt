add_library(loom_ai_ui STATIC workbench_view.cpp workbench_view.hpp workbench_files.cpp composer_menu.cpp composer_menu.hpp history_excerpt.hpp goal_editor.cpp
    local_markdown_browser.cpp workspace_media_pane.cpp workspace_media_pane.hpp workspace_review_pane.cpp workspace_review_pane.hpp reminder_schedule_editor.cpp reminder_schedule_editor.hpp reminder_dialog.cpp reminder_dialog.hpp workspace_search_pane.cpp workspace_search_pane.hpp workspace_browser.cpp workspace_browser.hpp workspace_catalog.cpp model_settings.cpp model_catalog_picker.cpp model_catalog_picker.hpp transcript_navigation.cpp transcript_navigation.hpp
    scheduled_workflow_dialog.cpp scheduled_workflow_dialog.hpp workflow_view.cpp workflow_schedule_view.cpp workflow_schedule_view.hpp
    plan_checklist.cpp plan_checklist.hpp user_question_card.cpp user_question_card.hpp context_summary_dialog.cpp context_summary_dialog.hpp
    conversation_diagnostics_dialog.cpp conversation_diagnostics_dialog.hpp send_scope.cpp workspace_search_view.cpp
    session_catalog_projection.cpp session_catalog_projection.hpp workspace_directory_reference.cpp workspace_read_artifact_view.cpp report_pdf.cpp report_pdf.hpp)
set_target_properties(loom_ai_ui PROPERTIES AUTOMOC ON)
target_compile_features(loom_ai_ui PUBLIC cxx_std_17)
target_include_directories(loom_ai_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(loom_ai_ui PUBLIC Qt5::Widgets LoomAi::Contracts PRIVATE loom_ai_model)
