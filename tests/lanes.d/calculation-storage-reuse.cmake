if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_calculation_storage_reuse)
    pineforge_add_unit_test(test_calculation_storage_reuse)
endif()
