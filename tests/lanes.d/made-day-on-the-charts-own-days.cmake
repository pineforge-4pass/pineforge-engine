if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_day_on_the_charts_own_days)
    pineforge_add_unit_test(test_made_day_on_the_charts_own_days)
endif()
