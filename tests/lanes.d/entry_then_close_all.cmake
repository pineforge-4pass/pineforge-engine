# A market strategy.entry on the other side and a strategy.close_all, called
# by one calculation in either order, leave the new entry's lot as the one
# open trade, with orders at the next open and with orders on the close.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_then_close_all)
    pineforge_add_unit_test(test_entry_then_close_all)
endif()
