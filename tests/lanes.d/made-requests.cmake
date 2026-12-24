# A script that makes 21 requests as it runs, held to the files and to the container of its plan.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_batch_process_memory_made_requests_13000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py made_requests_13000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:made_requests_strategy>
            $<TARGET_FILE:made_requests_strategy>)
endif()
