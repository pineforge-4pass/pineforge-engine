if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_bar_missing_before_an_auction)
    pineforge_add_unit_test(test_live_bar_missing_before_an_auction)
endif()
