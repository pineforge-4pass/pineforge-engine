# Its rows have to see every call, which Clang cannot count (see test_late_native_feed_work).
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    list(APPEND TEST_SOURCES test_order_repeated_work)
    pineforge_add_unit_test(test_order_repeated_work NO_DEFAULT_ROW ROWS
        test_order_step_formats sizes
        test_order_equity_reads orders
        test_order_position_counts positions)
endif()
