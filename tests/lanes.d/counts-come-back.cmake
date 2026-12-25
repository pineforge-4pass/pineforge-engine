if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_counts_come_back)
    pineforge_add_unit_test(test_counts_come_back)
endif()
