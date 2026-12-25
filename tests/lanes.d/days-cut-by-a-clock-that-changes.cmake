if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_cut_by_a_clock_that_changes)
    pineforge_add_unit_test(test_days_cut_by_a_clock_that_changes)
endif()
