if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cut_in_the_last_hour_of_a_day)
    pineforge_add_unit_test(test_cut_in_the_last_hour_of_a_day)
endif()
