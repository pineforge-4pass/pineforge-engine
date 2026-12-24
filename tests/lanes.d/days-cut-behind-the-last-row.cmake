if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_cut_behind_the_last_row)
    pineforge_add_unit_test(test_days_cut_behind_the_last_row)
endif()
