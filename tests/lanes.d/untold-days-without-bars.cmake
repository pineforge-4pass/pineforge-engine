if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_untold_days_without_bars)
    pineforge_add_unit_test(test_untold_days_without_bars)
endif()
