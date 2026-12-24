if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_open_at_midnight_utc)
    pineforge_add_unit_test(test_days_open_at_midnight_utc)
endif()
