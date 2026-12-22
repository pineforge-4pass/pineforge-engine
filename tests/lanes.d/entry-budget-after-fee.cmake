if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_budget_after_fee)
    pineforge_add_unit_test(test_entry_budget_after_fee)
endif()
