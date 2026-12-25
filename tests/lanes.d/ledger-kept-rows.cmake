if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_ledger_kept_rows)
    pineforge_add_unit_test(test_ledger_kept_rows)
endif()
