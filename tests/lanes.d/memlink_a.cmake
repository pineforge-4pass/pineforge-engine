if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_memlink_a)
    pineforge_add_unit_test(test_memlink_a)
endif()
