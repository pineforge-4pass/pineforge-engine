if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_dates_without_bar_on_file)
    pineforge_add_unit_test(test_dates_without_bar_on_file)
endif()
