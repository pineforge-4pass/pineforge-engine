if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_of_a_file_cut_on_sundays)
    pineforge_add_unit_test(test_several_days_of_a_file_cut_on_sundays)
endif()
