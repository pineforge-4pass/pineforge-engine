if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_open_with_told_hours)
    pineforge_add_unit_test(test_several_days_open_with_told_hours)
endif()
