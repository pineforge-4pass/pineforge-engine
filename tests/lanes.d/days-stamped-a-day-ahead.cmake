if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_stamped_a_day_ahead)
    pineforge_add_unit_test(test_days_stamped_a_day_ahead)
endif()
