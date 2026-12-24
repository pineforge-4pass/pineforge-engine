if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_history_ticks_closing_print)
    pineforge_add_unit_test(test_history_ticks_closing_print)
endif()
