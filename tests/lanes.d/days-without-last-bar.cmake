if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_without_last_bar)
    pineforge_add_unit_test(test_days_without_last_bar)
endif()
