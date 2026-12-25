if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_short_days_on_a_joined_chart)
    pineforge_add_unit_test(test_short_days_on_a_joined_chart)
endif()
