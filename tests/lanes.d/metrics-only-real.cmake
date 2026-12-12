if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
add_test(NAME test_run_json_metrics_only_real
    COMMAND ${CMAKE_COMMAND} -E env
        "PINEFORGE_METRICS_ONLY_CERTIFIED_SO=$<TARGET_FILE:metrics_only_certified_strategy>"
        "PINEFORGE_METRICS_ONLY_UNCERTIFIED_SO=$<TARGET_FILE:metrics_only_uncertified_strategy>"
        ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/run_pytest_no_skips.py
        --artifacts ${CMAKE_CURRENT_BINARY_DIR}/pytest-no-skips/test_run_json_metrics_only_real
        -- -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_metrics_only_real"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_metrics_only_real.py -k default_documents)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
add_test(NAME test_run_json_metrics_only_jailed_real
    COMMAND ${CMAKE_COMMAND} -E env
        "PINEFORGE_METRICS_ONLY_CERTIFIED_SO=$<TARGET_FILE:metrics_only_certified_strategy>"
        "PINEFORGE_METRICS_ONLY_UNCERTIFIED_SO=$<TARGET_FILE:metrics_only_uncertified_strategy>"
        ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/run_pytest_no_skips.py
        --artifacts
            "${CMAKE_CURRENT_BINARY_DIR}/pytest-no-skips/test_run_json_metrics_only_jailed_real"
        -- -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_metrics_only_jailed_real"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_metrics_only_real.py -k jailed_documents)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
add_test(NAME test_run_json_metrics_only_rss_real
    COMMAND ${CMAKE_COMMAND} -E env
        "PINEFORGE_METRICS_ONLY_CERTIFIED_SO=$<TARGET_FILE:metrics_only_certified_strategy>"
        "PINEFORGE_METRICS_ONLY_UNCERTIFIED_SO=$<TARGET_FILE:metrics_only_uncertified_strategy>"
        ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/scripts/run_pytest_no_skips.py
        --artifacts ${CMAKE_CURRENT_BINARY_DIR}/pytest-no-skips/test_run_json_metrics_only_rss_real
        -- -q -s -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_metrics_only_rss_real"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_metrics_only_real.py -k peak_rss)
set_tests_properties(test_run_json_metrics_only_rss_real PROPERTIES LABELS "mem;serial-slice" RUN_SERIAL TRUE)
endif()
endif()
endif()
