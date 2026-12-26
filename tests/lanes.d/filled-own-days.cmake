# A daily file of the exchange's own that a program has filled up to the whole calendar, on both roads.
# tests/CMakeLists.txt and runner/CMakeLists.txt build the library and the program under the same conditions.
if(PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_SOURCE_LAYER AND TARGET run_json_stdout_strategy AND UNIX
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_filled_own_days
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_filled_own_days.py
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:own_feeds_strategy>)
endif()
