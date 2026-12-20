if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_at_tick_bar_end)
    pineforge_add_unit_test(test_close_at_tick_bar_end)
endif()
