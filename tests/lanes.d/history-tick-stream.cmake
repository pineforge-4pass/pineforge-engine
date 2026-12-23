if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_tick_stream)
    pineforge_add_unit_test(test_history_tick_stream)
endif()
