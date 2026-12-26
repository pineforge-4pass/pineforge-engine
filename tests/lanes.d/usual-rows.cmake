list(APPEND TEST_SOURCES test_usual_rows)
pineforge_add_unit_test(test_usual_rows)
# How many rows of a price file pineforge-run looks at one by one.
# runner/CMakeLists.txt builds the libraries under the same conditions.
if(PINEFORGE_BUILD_BATCH_RUNNER AND TARGET run_json_stdout_strategy AND NOT PINEFORGE_LIVE_TSAN)
    add_test(NAME test_batch_csv_read_looks
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_batch_csv_read.py
            looks $<TARGET_FILE:pineforge-run-test> $<TARGET_FILE:batch_aux_security_strategy>)
endif()
