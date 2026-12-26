if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_on_file_ends_with_its_market)
    pineforge_add_unit_test(test_day_on_file_ends_with_its_market)
endif()
