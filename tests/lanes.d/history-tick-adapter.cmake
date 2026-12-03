if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_tick_adapter test_history_tick_flat_lower)
    pineforge_add_unit_test(test_history_tick_flat_lower)
endif()
