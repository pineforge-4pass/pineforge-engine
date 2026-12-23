if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_chart_periods)
    pineforge_add_unit_test(test_joined_chart_periods)
endif()
