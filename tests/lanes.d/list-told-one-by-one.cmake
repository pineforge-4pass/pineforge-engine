if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_list_told_one_by_one)
    pineforge_add_unit_test(test_list_told_one_by_one)
endif()
