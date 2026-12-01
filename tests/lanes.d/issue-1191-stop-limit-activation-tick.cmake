if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1191_stop_limit_activation_tick)
    pineforge_add_unit_test(test_issue_1191_stop_limit_activation_tick)
endif()
