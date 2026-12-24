if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_outer_bars_out_of_order)
    pineforge_add_unit_test(test_outer_bars_out_of_order)
endif()
