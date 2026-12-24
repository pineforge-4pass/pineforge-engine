# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_price_tick_once)
    pineforge_add_unit_test(test_price_tick_once)
endif()
