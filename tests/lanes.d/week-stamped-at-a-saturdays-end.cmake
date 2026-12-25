if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_stamped_at_a_saturdays_end)
    pineforge_add_unit_test(test_week_stamped_at_a_saturdays_end)
endif()
