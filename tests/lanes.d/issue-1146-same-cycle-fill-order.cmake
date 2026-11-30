if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1146_same_cycle_fill_order)
    pineforge_add_unit_test(test_issue_1146_same_cycle_fill_order)
endif()
