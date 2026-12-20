if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pine_margin_one_rule)
    pineforge_add_unit_test(test_pine_margin_one_rule)
endif()
