if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1393_coof_mixed_cascade)
    pineforge_add_unit_test(test_issue_1393_coof_mixed_cascade)
endif()
