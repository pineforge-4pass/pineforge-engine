if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_security_lookahead_delivery)
    pineforge_add_unit_test(test_security_lookahead_delivery)
endif()
