if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_month_cut_by_utc)
    pineforge_add_unit_test(test_last_month_cut_by_utc)
endif()
