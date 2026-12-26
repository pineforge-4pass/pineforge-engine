# An open quotation mark in a price file: the runner and the count of rows ahead of a run with a report window.
if(PINEFORGE_BUILD_BATCH_RUNNER)
    pineforge_add_unit_test(planner_reads NO_DEFAULT_ROW)
    add_test(NAME test_open_quote_planner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_open_quote_planner.py
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:planner_reads>)
endif()
