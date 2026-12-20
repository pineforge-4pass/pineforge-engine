if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    list(APPEND TEST_SOURCES test_scratch_write_back)
    pineforge_add_unit_test(test_scratch_write_back)
endif()
