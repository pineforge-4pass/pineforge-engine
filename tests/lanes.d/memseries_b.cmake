if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_memseries_b)
    pineforge_add_unit_test(test_memseries_b)
endif()
