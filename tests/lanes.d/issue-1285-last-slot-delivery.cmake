if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1285_last_slot_delivery)
    pineforge_add_unit_test(test_issue_1285_last_slot_delivery)
endif()
