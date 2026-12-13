list(APPEND TEST_SOURCES test_order_bars)
pineforge_add_unit_test(test_order_bars)
add_test(NAME test_order_v44_groups COMMAND test_order_bars
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/order_machine_v44/groups-mixed.tsv")
