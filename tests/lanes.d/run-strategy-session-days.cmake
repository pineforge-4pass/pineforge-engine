if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_run_strategy_session_days
        COMMAND ${CMAKE_COMMAND} -E env
            "PF_OWN_FEEDS_SO=$<TARGET_FILE:own_feeds_strategy>"
            "PF_NO_OWN_FEEDS_SO=$<TARGET_FILE:run_json_stdout_strategy>"
            ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_strategy_session_days"
            ${PROJECT_SOURCE_DIR}/tests/test_run_strategy_session_days.py)
endif()
