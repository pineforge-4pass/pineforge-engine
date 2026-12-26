if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bars_stamped_on_another_date)
    pineforge_add_unit_test(test_bars_stamped_on_another_date)
endif()
