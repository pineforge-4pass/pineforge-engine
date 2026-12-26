if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_holidays_counted_as_days)
    pineforge_add_unit_test(test_holidays_counted_as_days)
endif()
