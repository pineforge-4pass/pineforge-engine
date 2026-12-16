if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1189_constant_tick_control)
    pineforge_add_unit_test(test_issue_1189_constant_tick_control)
endif()
