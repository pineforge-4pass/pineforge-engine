if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weekend_that_trades_in_files_dated_in_front)
    pineforge_add_unit_test(test_weekend_that_trades_in_files_dated_in_front)
endif()
