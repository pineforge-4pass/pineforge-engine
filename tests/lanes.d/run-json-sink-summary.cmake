# Preflight discovers the same Python rows through docker's glob.
add_test(NAME test_run_json_sink_summary_l9b
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_run_json_sink_summary_l9b"
        ${PROJECT_SOURCE_DIR}/tests/test_run_json_sink_summary.py -k "not native")
# The native rows need the report-sink and outputs module paths in their environment,
# which a lane file may not set. They are registered, with that environment, in
# the matching fence at the end of tests/CMakeLists.txt.
