if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_of_a_saturday_before_a_day_off)
    pineforge_add_unit_test(test_week_of_a_saturday_before_a_day_off)
endif()
