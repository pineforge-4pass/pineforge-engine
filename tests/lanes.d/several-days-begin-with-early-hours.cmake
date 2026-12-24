if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_begin_with_early_hours)
    pineforge_add_unit_test(test_several_days_begin_with_early_hours)
endif()
