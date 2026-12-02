if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1128_pooc_close_cancel_flatten_gate)
    pineforge_add_unit_test(test_issue_1128_pooc_close_cancel_flatten_gate)
endif()
