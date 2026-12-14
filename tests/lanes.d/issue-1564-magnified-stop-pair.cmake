if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1564_magnified_stop_pair)
    pineforge_add_unit_test(test_issue_1564_magnified_stop_pair)
endif()
