if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_vwap_other_symbol)
    pineforge_add_unit_test(test_requested_vwap_other_symbol)
endif()
