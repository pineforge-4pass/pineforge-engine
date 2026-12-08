if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1156_pyramiding_close_cancel_turn)
    pineforge_add_unit_test(test_issue_1156_pyramiding_close_cancel_turn)
endif()
