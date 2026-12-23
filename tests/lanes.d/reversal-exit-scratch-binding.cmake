# The run-owner regression also drives a bare native host without project().
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_run_setup_exit_scratch_binding)
    pineforge_add_unit_test(test_run_setup_exit_scratch_binding)
endif()

# Use the same module as the JSON memory tests.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_run_json_turn_exit
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_run_json_turn_exit.py
            $<TARGET_FILE:run_json_process_memory_strategy>)
endif()
