if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reopen_fills_in_open_order)
    pineforge_add_unit_test(test_reopen_fills_in_open_order)
endif()
