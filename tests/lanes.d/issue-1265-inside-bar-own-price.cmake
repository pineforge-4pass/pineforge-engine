if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1265_inside_bar_own_price)
    pineforge_add_unit_test(test_issue_1265_inside_bar_own_price)
endif()
