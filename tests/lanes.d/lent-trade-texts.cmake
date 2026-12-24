if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_lent_trade_texts)
    pineforge_add_unit_test(test_lent_trade_texts)
endif()
