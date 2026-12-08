if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1423_bucket_last_slot_only)
    pineforge_add_unit_test(test_issue_1423_bucket_last_slot_only)
endif()
