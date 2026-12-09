if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_leg_friday_limit_fill)
    pineforge_add_unit_test(test_night_leg_friday_limit_fill)
endif()
