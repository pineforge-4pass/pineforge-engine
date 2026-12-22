add_test(NAME test_give_back_pages_source
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_give_back_pages_source.py)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_give_back_pages)
    pineforge_add_unit_test(test_give_back_pages)
endif()
