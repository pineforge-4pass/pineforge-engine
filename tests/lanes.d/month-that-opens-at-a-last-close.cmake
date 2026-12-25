if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_that_opens_at_a_last_close)
    pineforge_add_unit_test(test_month_that_opens_at_a_last_close)
endif()
