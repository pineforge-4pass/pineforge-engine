if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_host_margin_receipt)
    pineforge_add_unit_test(test_host_margin_receipt)
endif()
