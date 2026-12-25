if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_week_beside_an_untold_day_off)
    pineforge_add_unit_test(test_requested_week_beside_an_untold_day_off)
endif()
