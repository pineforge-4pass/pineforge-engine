if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_bar_first_day)
    pineforge_add_unit_test(test_live_bar_first_day)
endif()
