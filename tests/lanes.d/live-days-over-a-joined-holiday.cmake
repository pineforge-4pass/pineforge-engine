if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_days_over_a_joined_holiday)
    pineforge_add_unit_test(test_live_days_over_a_joined_holiday)
endif()
