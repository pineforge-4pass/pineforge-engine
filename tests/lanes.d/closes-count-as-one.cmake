if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_closes_count_as_one)
    pineforge_add_unit_test(test_closes_count_as_one)
endif()
