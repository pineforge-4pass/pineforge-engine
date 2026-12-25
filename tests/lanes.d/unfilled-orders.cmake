if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_unfilled_orders)
    pineforge_add_unit_test(test_unfilled_orders NO_DEFAULT_ROW ROWS
        test_unfilled_orders_replaced replaced
        test_unfilled_orders_ticks ticks
        test_unfilled_orders_cancelled cancelled
        test_unfilled_orders_bracket bracket
        test_unfilled_orders_moving moving
        test_unfilled_orders_limited limited
        test_unfilled_orders_refused refused
        test_unfilled_orders_filled_lots filled_lots
        test_unfilled_orders_filled_order filled_order
        test_unfilled_orders_names names
        test_unfilled_orders_sizes sizes)
    list(APPEND TEST_SOURCES test_order_reader_pause)
    pineforge_add_unit_test(test_order_reader_pause)
    set_tests_properties(test_unfilled_orders_replaced test_unfilled_orders_ticks
        test_unfilled_orders_cancelled test_unfilled_orders_bracket test_unfilled_orders_moving
        test_unfilled_orders_limited test_unfilled_orders_refused test_unfilled_orders_filled_lots
        test_unfilled_orders_filled_order test_unfilled_orders_names
        test_unfilled_orders_sizes test_order_reader_pause
        PROPERTIES LABELS "mem;LAB-DISKSCRATCH")
endif()
