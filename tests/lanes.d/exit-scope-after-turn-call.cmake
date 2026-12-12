if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_scope_after_turn_call)
    pineforge_add_unit_test(test_exit_scope_after_turn_call)
endif()
