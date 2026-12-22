if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_order_text_bytes)
    pineforge_add_unit_test(test_order_text_bytes)
endif()
