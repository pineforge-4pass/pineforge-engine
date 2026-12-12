if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_margin_open_order_frozen_close)
    pineforge_add_unit_test(test_margin_open_order_frozen_close)
endif()
