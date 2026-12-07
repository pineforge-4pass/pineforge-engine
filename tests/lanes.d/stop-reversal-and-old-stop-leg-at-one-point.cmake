if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_stop_reversal_and_old_stop_leg_at_one_point)
    pineforge_add_unit_test(test_stop_reversal_and_old_stop_leg_at_one_point)
endif()
