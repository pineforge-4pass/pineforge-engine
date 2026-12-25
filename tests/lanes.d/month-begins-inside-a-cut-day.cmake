if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_begins_inside_a_cut_day)
    pineforge_add_unit_test(test_month_begins_inside_a_cut_day)
endif()
