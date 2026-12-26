# The exchange's own bars that version 2.0.2 refused and a run reads today, on both roads.
# tests/CMakeLists.txt and runner/CMakeLists.txt build the library and the program under the same conditions.
if(PINEFORGE_BUILD_BATCH_RUNNER AND PINEFORGE_BUILD_SOURCE_LAYER AND TARGET run_json_stdout_strategy AND UNIX
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_file_refused_before
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_file_refused_before.py
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:own_feeds_strategy>)
endif()
