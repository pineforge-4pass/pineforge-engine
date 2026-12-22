# Two times are compared, so no other test runs beside this one. The library is that of run-json-process-memory.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_run_json_request_time
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_PROCESS_MEMORY_SO=$<TARGET_FILE:run_json_process_memory_strategy>"
            ${Python3_EXECUTABLE} -B -m pytest -v -s -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_request_time"
            ${PROJECT_SOURCE_DIR}/tests/test_run_json_request_time.py)
    set_tests_properties(test_run_json_request_time PROPERTIES LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
