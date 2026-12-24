if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_period_close_from_midnight)
    pineforge_add_unit_test(test_period_close_from_midnight)
endif()
