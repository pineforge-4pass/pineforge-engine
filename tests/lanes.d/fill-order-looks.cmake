# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_fill_order_looks)
    pineforge_add_unit_test(test_fill_order_looks)
endif()
