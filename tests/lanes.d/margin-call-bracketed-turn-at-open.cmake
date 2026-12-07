if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_margin_call_bracketed_turn_at_open)
    pineforge_add_unit_test(test_margin_call_bracketed_turn_at_open)
endif()
