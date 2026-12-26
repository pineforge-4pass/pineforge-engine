# A price file whose times are in another unit than milliseconds, or days alone, in every reader of one.
# runner/CMakeLists.txt builds the libraries under the same conditions.
if(PINEFORGE_BUILD_BATCH_RUNNER AND TARGET run_json_stdout_strategy AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_stamp_units
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_stamp_units.py
            batch $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
endif()
if(PINEFORGE_BUILD_LIVE_RUNNER)
    add_test(NAME test_stamp_units_live
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_stamp_units.py
            live $<TARGET_FILE:pineforge-live> $<TARGET_FILE:native_live_example>)
endif()
