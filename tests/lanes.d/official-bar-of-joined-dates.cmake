if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_bar_of_joined_dates)
    pineforge_add_unit_test(test_official_bar_of_joined_dates)
endif()
