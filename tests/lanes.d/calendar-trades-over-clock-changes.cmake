if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_calendar_trades_over_clock_changes)
    pineforge_add_unit_test(test_calendar_trades_over_clock_changes)
endif()
