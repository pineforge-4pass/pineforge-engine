# What each program says of a library that another version of PineForge built. Python loads the module, so it is
# not instrumented.
if(UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE AND NOT PINEFORGE_LIVE_TSAN)
    if(PINEFORGE_BUILD_BATCH_RUNNER)
        add_test(NAME test_library_of_another_version_batch
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_library_of_another_version.py
                $<TARGET_FILE:strategy_abi_stamp_7> $<TARGET_FILE:pineforge-run>)
    endif()
    if(PINEFORGE_BUILD_LIVE_RUNNER)
        add_test(NAME test_library_of_another_version_live
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_library_of_another_version.py
                $<TARGET_FILE:strategy_abi_stamp_7> $<TARGET_FILE:pineforge-live>)
    endif()
endif()
