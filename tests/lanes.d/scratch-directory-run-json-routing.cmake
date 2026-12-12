# Preflight collects docker/run_json_misc2_test.py; the real tmpfs test is separate.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME test_s4e_misc2_tmpfs
        COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_s4e_misc2_tmpfs"
            ${PROJECT_SOURCE_DIR}/tests/test_run_json_misc2_tmpfs.py)
endif()
