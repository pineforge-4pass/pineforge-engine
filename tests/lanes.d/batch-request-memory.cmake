# Whole runs whose peaks and times are compared: a Release build, and no other test at the same time.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_batch_request_memory_even
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_request_memory.py even
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:ten_requests_strategy>)
    add_test(NAME test_batch_request_memory_uneven
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_request_memory.py uneven
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:ten_requests_strategy>)
    set_tests_properties(test_batch_request_memory_even test_batch_request_memory_uneven PROPERTIES
        LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
