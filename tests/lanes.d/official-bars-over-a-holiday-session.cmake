if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_bars_over_a_holiday_session)
    pineforge_add_unit_test(test_official_bars_over_a_holiday_session)
endif()
