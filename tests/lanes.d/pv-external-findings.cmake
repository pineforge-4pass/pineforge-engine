if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pv_external_findings)
    pineforge_add_unit_test(test_pv_external_findings)
endif()
