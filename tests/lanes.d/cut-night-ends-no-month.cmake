if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cut_night_ends_no_month_on_file)
    pineforge_add_unit_test(test_cut_night_ends_no_month_on_file)
endif()
