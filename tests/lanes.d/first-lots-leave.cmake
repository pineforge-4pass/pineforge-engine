list(APPEND TEST_SOURCES test_row_list)
pineforge_add_unit_test(test_row_list)
# The work counters are part of the debug library.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_first_lots_leave)
    pineforge_add_unit_test(test_first_lots_leave)
endif()
