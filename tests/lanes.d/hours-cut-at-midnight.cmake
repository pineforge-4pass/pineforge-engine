if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_hours_cut_at_midnight)
    pineforge_add_unit_test(test_hours_cut_at_midnight)
endif()
# The sentence of that warning ahead of the figures, in the three programs. runner/CMakeLists.txt and tests/CMakeLists.txt
# build the two libraries under the same conditions.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_LIVE_RUNNER
   AND TARGET run_json_stdout_strategy AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_read_first
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_read_first.py
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:pineforge-live> $<TARGET_FILE:batch_price_step_strategy>
            $<TARGET_FILE:symbol_facts_strategy> $<TARGET_FILE:pineforge_window_plan>)
endif()
