add_test(NAME test_result_file_python
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_result_file.py)
list(APPEND TEST_SOURCES test_result_file)
pineforge_add_unit_test(test_result_file)
add_test(NAME test_result_file_readers
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_result_file_readers.py
            $<TARGET_FILE:test_result_file>)
add_test(NAME test_result_file_page
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_result_file_page.py ${CMAKE_C_COMPILER})
if(UNIX)
    add_test(NAME test_sink_finalize_blocks
        COMMAND ${Python3_EXECUTABLE} -B -m pytest -q -p no:cacheprovider
            --basetemp "${CMAKE_BINARY_DIR}/pytest-tmp/test_sink_finalize_blocks"
            ${PROJECT_SOURCE_DIR}/docker/pineforge_sink_finalize_blocks_test.py)
endif()
