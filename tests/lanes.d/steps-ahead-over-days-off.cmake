if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_steps_ahead_over_days_off)
    pineforge_add_unit_test(test_steps_ahead_over_days_off)
endif()
