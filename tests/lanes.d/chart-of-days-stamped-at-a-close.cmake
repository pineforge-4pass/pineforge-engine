if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_of_days_stamped_at_a_close)
    pineforge_add_unit_test(test_chart_of_days_stamped_at_a_close)
endif()
