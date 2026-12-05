if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_aux_security_finer_feed)
    pineforge_add_unit_test(test_aux_security_finer_feed)
endif()
