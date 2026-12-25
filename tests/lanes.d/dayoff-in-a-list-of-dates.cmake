if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_dayoff_in_a_list_of_dates)
    pineforge_add_unit_test(test_dayoff_in_a_list_of_dates)
endif()
