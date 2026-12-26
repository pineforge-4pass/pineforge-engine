# The exchange's own days, weeks and months of a chart that are shorter than their timeframe says, on both roads.
# runner/CMakeLists.txt builds the libraries under the same conditions.
if(PINEFORGE_BUILD_BATCH_RUNNER AND TARGET run_json_stdout_strategy AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_own_feed_openings
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_own_feed_openings.py
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
endif()
