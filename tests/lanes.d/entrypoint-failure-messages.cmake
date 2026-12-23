add_test(NAME test_entrypoint_failure_messages
    COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
        --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_entrypoint_failure_messages"
        ${PROJECT_SOURCE_DIR}/tests/test_entrypoint_failure_messages.py)
