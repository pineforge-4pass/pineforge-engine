if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_one_list_of_days)
    pineforge_add_unit_test(test_one_list_of_days)
endif()
