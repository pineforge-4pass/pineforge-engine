if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX AND NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE)
    add_test(NAME test_run_json_own_feeds
        COMMAND ${CMAKE_COMMAND} -E env
            "PF_OWN_FEEDS_SO=$<TARGET_FILE:own_feeds_strategy>"
            "PF_NO_OWN_FEEDS_SO=$<TARGET_FILE:run_json_stdout_strategy>"
            "PF_OWN_FEEDS_PLAN=$<TARGET_FILE:pineforge_window_plan>"
            ${Python3_EXECUTABLE} -B -m pytest -v -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_own_feeds"
            ${PROJECT_SOURCE_DIR}/docker/own_feeds_test.py)
endif()
