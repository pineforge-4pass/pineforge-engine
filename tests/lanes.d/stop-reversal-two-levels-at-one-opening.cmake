if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_stop_reversal_two_levels_at_one_opening)
    pineforge_add_unit_test(test_stop_reversal_two_levels_at_one_opening)
endif()
