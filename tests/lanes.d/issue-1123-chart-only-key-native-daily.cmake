if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1123_chart_only_key_native_daily)
    pineforge_add_unit_test(test_issue_1123_chart_only_key_native_daily)
endif()
