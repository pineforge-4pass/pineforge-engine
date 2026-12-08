add_test(NAME test_run_strategy_sink_l9c
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_strategy_sink_l9c"
        ${PROJECT_SOURCE_DIR}/tests/test_run_strategy_sink.py)
