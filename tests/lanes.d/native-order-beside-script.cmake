if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_native_order_beside_script)
    pineforge_add_unit_test(test_native_order_beside_script)
endif()
