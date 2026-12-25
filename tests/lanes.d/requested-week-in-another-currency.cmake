if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_week_in_another_currency)
    pineforge_add_unit_test(test_requested_week_in_another_currency)
endif()
