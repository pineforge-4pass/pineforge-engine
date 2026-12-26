# A price file whose times are in another unit than milliseconds, in every reader of one. runner/CMakeLists.txt builds
# the library under the same conditions.
if(PINEFORGE_BUILD_BATCH_RUNNER AND TARGET run_json_stdout_strategy AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_stamp_units
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_stamp_units.py
            $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
endif()
