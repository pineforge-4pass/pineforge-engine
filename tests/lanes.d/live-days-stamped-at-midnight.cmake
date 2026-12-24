if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_days_stamped_at_midnight)
    pineforge_add_unit_test(test_live_days_stamped_at_midnight)
endif()
