# Piecewise byte oracle and report writer call bounds.
add_test(NAME test_run_json_stream_fastpath
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_stream_fastpath"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_stream_fastpath.py)
