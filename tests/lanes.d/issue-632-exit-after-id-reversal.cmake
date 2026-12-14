if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_632_exit_after_id_reversal)
    pineforge_add_unit_test(test_issue_632_exit_after_id_reversal)
endif()
