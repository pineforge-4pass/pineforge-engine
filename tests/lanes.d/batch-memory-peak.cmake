# Peaks of whole programs: a Release build, and no other test at the same time.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_batch_memory_peak_runner
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_memory_peak.py runner
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_memory_peak_strategy>)
    add_test(NAME test_batch_memory_peak_harness
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_memory_peak.py harness
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_memory_peak_strategy>)
    set_tests_properties(test_batch_memory_peak_runner test_batch_memory_peak_harness PROPERTIES
        LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
