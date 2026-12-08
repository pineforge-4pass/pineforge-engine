if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The test environment supplies pytest; a missing module fails this row.
    add_test(NAME test_quota_finalize
        COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_quota_finalize"
            ${PROJECT_SOURCE_DIR}/docker/quota_finalize_test.py)
endif()
