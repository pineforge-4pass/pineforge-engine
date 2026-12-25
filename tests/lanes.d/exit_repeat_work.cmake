list(APPEND TEST_SOURCES test_exit_repeat_work test_exit_repeat_ways)
pineforge_add_unit_test(test_exit_repeat_work)
pineforge_add_unit_test(test_exit_repeat_ways)
# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_exit_repeat_asks test_exit_moved_prices_work)
    pineforge_add_unit_test(test_exit_repeat_asks)
    pineforge_add_unit_test(test_exit_moved_prices_work)
endif()
