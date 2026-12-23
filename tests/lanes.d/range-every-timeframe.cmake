if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_range_start)
    pineforge_add_unit_test(test_range_start)
    list(APPEND TEST_SOURCES test_last_chart_bar)
    pineforge_add_unit_test(test_last_chart_bar)
    list(APPEND TEST_SOURCES test_joined_bar_first_day)
    pineforge_add_unit_test(test_joined_bar_first_day)
endif()

# A range over each kind of chart, request, market and file, through both programs.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER AND UNIX
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_range_day
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py day
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_week
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py week
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_month
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py month
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_45_minutes
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py 45_minutes
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_10_minutes
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py 10_minutes
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_request_60
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py request_60
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_request_240
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py request_240
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_other_zone
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py other_zone
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_binary_chart
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py binary_chart
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_long_warmup
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py long_warmup
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_cut_end
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py cut_end
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_3_days
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py 3_days
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_listed_days
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py listed_days
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
    add_test(NAME test_range_stock_3_days
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_range_programs.py stock_3_days
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:range_closes_strategy>
            $<TARGET_FILE:pineforge_window_plan>)
endif()
