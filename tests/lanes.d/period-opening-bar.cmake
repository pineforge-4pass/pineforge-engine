
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_period_opening_bar)
    pineforge_add_unit_test(test_period_opening_bar)
endif()
