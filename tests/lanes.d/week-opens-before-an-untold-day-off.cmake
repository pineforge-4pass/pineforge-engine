if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_opens_before_an_untold_day_off)
    pineforge_add_unit_test(test_week_opens_before_an_untold_day_off)
endif()
