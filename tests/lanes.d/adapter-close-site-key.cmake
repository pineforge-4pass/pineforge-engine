if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_adapter_close_site_key)
    pineforge_add_unit_test(test_adapter_close_site_key)
endif()
