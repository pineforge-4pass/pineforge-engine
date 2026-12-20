if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_money_test_at_opens)
    pineforge_add_unit_test(test_money_test_at_opens)
endif()
