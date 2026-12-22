list(APPEND TEST_SOURCES test_order_cancel_book)
pineforge_add_unit_test(test_order_cancel_book)
# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_order_cancel_work)
    pineforge_add_unit_test(test_order_cancel_work)
endif()
