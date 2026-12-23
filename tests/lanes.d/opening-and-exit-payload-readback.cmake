# Native reader row.
if(UNIX)
    list(APPEND TEST_SOURCES test_o1s2_native_readers)
    pineforge_add_unit_test(test_o1s2_native_readers)
endif()
