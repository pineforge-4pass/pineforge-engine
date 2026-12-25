if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_told_dates_of_several_entries)
    pineforge_add_unit_test(test_told_dates_of_several_entries)
endif()
