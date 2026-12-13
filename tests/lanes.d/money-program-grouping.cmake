if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_money_program_grouping)
    pineforge_add_unit_test(test_money_program_grouping)
endif()
