if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reversal_fill_bar_leg)
    pineforge_add_unit_test(test_reversal_fill_bar_leg)
endif()
