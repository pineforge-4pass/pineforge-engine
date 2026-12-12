if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_repeated_order_keeps_place)
    pineforge_add_unit_test(test_repeated_order_keeps_place)
endif()
