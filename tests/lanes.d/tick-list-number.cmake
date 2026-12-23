# Whole runs of both programs that calculate at every tick of history, held to their plan's number.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_tick_list_number_limit_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py limit runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_limit_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py limit harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_closed_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py closed runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_closed_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py closed harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_memory_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py memory runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_memory_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py memory harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_files_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py files runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_files_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py files harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_report_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py report runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_report_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py report harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    set_tests_properties(
        test_tick_list_number_limit_runner test_tick_list_number_limit_harness
        test_tick_list_number_closed_runner test_tick_list_number_closed_harness
        test_tick_list_number_files_runner test_tick_list_number_files_harness
        PROPERTIES LABELS "slow;mem")
    # These two compare highest uses, so no other test runs at the same time.
    add_test(NAME test_tick_list_number_growth_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py growth runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_number_growth_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_number.py growth harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    set_tests_properties(test_tick_list_number_growth_runner test_tick_list_number_growth_harness PROPERTIES
        LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
