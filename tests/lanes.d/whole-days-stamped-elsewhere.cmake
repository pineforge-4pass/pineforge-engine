if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_whole_days_stamped_elsewhere)
    pineforge_add_unit_test(test_whole_days_stamped_elsewhere)
endif()
