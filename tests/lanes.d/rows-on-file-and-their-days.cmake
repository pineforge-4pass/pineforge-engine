foreach(_test IN ITEMS test_trading_day_of_row test_bar_of_date)
    list(APPEND TEST_SOURCES ${_test})
    pineforge_add_unit_test(${_test})
endforeach()
