if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1482_stoch_flat_window_hold)
    pineforge_add_unit_test(test_issue_1482_stoch_flat_window_hold)
endif()
