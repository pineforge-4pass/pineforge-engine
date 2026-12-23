if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_run_json_bare_ticker_pro_name_listing
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_BARE_TICKER_STRATEGY_SO=$<TARGET_FILE:bare_ticker_request_strategy>"
            ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_bare_ticker_pro_name_listing"
            ${PROJECT_SOURCE_DIR}/tests/test_c1e2e_bare_ticker.py)
endif()
# The same runs with the native program.
if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_BATCH_RUNNER AND UNIX
   AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_batch_bare_ticker_pro_name_listing
        COMMAND ${CMAKE_COMMAND} -E env
            "PINEFORGE_BARE_TICKER_STRATEGY_SO=$<TARGET_FILE:bare_ticker_request_strategy>"
            "PINEFORGE_BARE_TICKER_RUNNER=$<TARGET_FILE:pineforge-run>"
            ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_batch_bare_ticker_pro_name_listing"
            ${PROJECT_SOURCE_DIR}/tests/test_c1e2e_bare_ticker.py)
endif()
