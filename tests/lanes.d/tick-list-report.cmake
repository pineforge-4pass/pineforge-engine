# Whole runs of both programs over the list of a run that calculates at every tick of history.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_tick_list_bytes_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py bytes runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>
            $<TARGET_FILE:tick_list_whole_text_strategy>)
    add_test(NAME test_tick_list_bytes_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py bytes harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>
            $<TARGET_FILE:tick_list_whole_text_strategy>)
    add_test(NAME test_tick_list_closed_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py closed runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_closed_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py closed harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_descriptor_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py descriptor runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_descriptor_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py descriptor harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_result_file_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py result_file runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_result_file_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py result_file harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    # These two compare highest uses, so no other test runs at the same time.
    add_test(NAME test_tick_list_memory_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py memory runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    add_test(NAME test_tick_list_memory_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tick_list_report.py memory harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:tick_list_strategy>)
    set_tests_properties(test_tick_list_memory_runner test_tick_list_memory_harness PROPERTIES
        LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
