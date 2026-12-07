if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1155_explicit_qty_turn_after_close)
    pineforge_add_unit_test(test_issue_1155_explicit_qty_turn_after_close)
endif()
