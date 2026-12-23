# A run with as many orders, lots and exits at one moment as its settings allow, and one that closes
# three trades for each bar, both held to their plan's files. And the first of them with its files in
# memory, beside a report channel too, in a process that can see whether a block went to a disk.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_batch_process_memory_live_files_2000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py live_files_2000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_live_files_strategy>
            $<TARGET_FILE:batch_live_files_strategy>)
    add_test(NAME test_batch_process_memory_memory_files_2000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py memory_files_2000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_live_files_strategy>
            $<TARGET_FILE:batch_live_files_strategy>)
    add_test(NAME test_batch_process_memory_harness_memory_files_2000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py harness_memory_files_2000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_live_files_strategy>
            $<TARGET_FILE:batch_live_files_strategy>)
    add_test(NAME test_batch_process_memory_memory_files_channel_2000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py memory_files_channel_2000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_live_files_strategy>
            $<TARGET_FILE:batch_live_files_strategy>)
    add_test(NAME test_batch_process_memory_memory_files_refused
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py memory_files_refused
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_live_files_strategy>
            $<TARGET_FILE:batch_live_files_strategy>)
    add_test(NAME test_batch_process_memory_harness_memory_files_refused
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py harness_memory_files_refused
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_live_files_strategy>
            $<TARGET_FILE:batch_live_files_strategy>)
    add_test(NAME test_batch_process_memory_many_trades_15000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py many_trades_15000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_process_memory_strategy>
            $<TARGET_FILE:batch_process_memory_strategy>)
    add_test(NAME test_batch_process_memory_harness_many_trades_15000
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_process_memory.py harness_many_trades_15000
            $<TARGET_FILE:pineforge-run> $<TARGET_FILE:batch_process_memory_strategy>
            $<TARGET_FILE:batch_process_memory_strategy>)
endif()
