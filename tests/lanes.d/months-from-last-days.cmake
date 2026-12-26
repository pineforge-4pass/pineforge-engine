if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_months_from_last_days)
    pineforge_add_unit_test(test_months_from_last_days)
endif()
