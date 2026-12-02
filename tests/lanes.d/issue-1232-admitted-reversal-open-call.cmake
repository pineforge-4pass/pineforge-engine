if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1232_admitted_reversal_open_call)
    pineforge_add_unit_test(test_issue_1232_admitted_reversal_open_call)
endif()
