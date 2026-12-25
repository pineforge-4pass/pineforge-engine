if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exchange_file_ends_before_days_stamped_ahead)
    pineforge_add_unit_test(test_exchange_file_ends_before_days_stamped_ahead)
endif()
