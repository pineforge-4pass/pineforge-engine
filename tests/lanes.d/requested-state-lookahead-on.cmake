if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_state_lookahead_on)
    pineforge_add_unit_test(test_requested_state_lookahead_on)
endif()
