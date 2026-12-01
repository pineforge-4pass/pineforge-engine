if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1058_pyr1_other_id_after_close)
    pineforge_add_unit_test(test_issue_1058_pyr1_other_id_after_close)
endif()
