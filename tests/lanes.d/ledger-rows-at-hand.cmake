if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_ledger_rows_at_hand)
    pineforge_add_unit_test(test_ledger_rows_at_hand)
endif()
