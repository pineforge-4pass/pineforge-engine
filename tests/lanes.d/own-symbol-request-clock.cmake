if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_symbol_request_clock)
    pineforge_add_unit_test(test_own_symbol_request_clock)
endif()
