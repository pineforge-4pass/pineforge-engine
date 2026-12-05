if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_fill_bracket_rules_together)
    pineforge_add_unit_test(test_entry_fill_bracket_rules_together)
endif()
