if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_losing_days_close)
    pineforge_add_unit_test(test_losing_days_close)
endif()
