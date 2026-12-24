if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_tick_coverage_rows)
    pineforge_add_unit_test(test_history_tick_coverage_rows NO_DEFAULT_ROW ROWS
        test_history_tick_coverage_held held
        test_history_tick_coverage_highest highest
        test_history_tick_coverage_text text
        test_history_tick_coverage_pieces pieces
        test_history_tick_coverage_refused refused
        test_history_tick_coverage_closed closed
        test_history_tick_coverage_no_folder no_folder)
    set_tests_properties(test_history_tick_coverage_held test_history_tick_coverage_highest
        PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
endif()
