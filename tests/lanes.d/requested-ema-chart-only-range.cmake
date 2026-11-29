if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_ema_chart_only_range)
    pineforge_add_unit_test(test_requested_ema_chart_only_range)
endif()
