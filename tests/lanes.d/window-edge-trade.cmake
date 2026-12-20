if(UNIX)
    list(APPEND TEST_SOURCES test_window_edge_trade)
    pineforge_add_unit_test(test_window_edge_trade)
endif()
