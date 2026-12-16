if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_tick_exit_after_turn)
    pineforge_add_unit_test(test_tick_exit_after_turn)
endif()
