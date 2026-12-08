add_executable(loom_ai_ui_tests workbench_view_tests.cpp)
target_link_libraries(loom_ai_ui_tests PRIVATE loom_ai_ui)
add_test(NAME ui.workbench COMMAND loom_ai_ui_tests)
set_tests_properties(ui.workbench PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
