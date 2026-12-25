if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_longer_periods_end_with_their_week)
    pineforge_add_unit_test(test_longer_periods_end_with_their_week)
endif()
