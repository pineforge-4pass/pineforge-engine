if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_time_offset_on_stamped_days)
    pineforge_add_unit_test(test_time_offset_on_stamped_days)
endif()
