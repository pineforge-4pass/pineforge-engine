if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_serious_memory_orders)
    pineforge_add_unit_test(test_serious_memory_orders)
endif()
