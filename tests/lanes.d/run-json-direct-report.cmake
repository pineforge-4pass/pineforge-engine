if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
if(CMAKE_BUILD_TYPE STREQUAL "Release")
add_test(NAME test_run_json_direct_report_real
    COMMAND ${CMAKE_COMMAND} -E env
        "PINEFORGE_REPORT_ROWS_SO=$<TARGET_FILE:report_rows_strategy>"
        ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/run_pytest_no_skips.py
        --artifacts ${CMAKE_CURRENT_BINARY_DIR}/pytest-no-skips/test_run_json_direct_report_real
        -- -q -s -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_direct_report_real"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_direct_report_real.py)
set_tests_properties(test_run_json_direct_report_real PROPERTIES LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
endif()
endif()
