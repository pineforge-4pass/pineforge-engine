if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_bar_end_order)
    pineforge_add_unit_test(test_live_bar_end_order)
endif()
