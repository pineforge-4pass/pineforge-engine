if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_off_with_its_saturday_in_several_days)
    pineforge_add_unit_test(test_day_off_with_its_saturday_in_several_days)
endif()
