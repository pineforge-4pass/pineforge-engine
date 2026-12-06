if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1329_native_extreme_ties)
    pineforge_add_unit_test(test_issue_1329_native_extreme_ties)
endif()
