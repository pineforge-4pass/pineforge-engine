if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1485_leg_quantity_rows)
    pineforge_add_unit_test(test_issue_1485_leg_quantity_rows)
endif()
