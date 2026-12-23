list(APPEND TEST_SOURCES test_rows_by_name)
pineforge_add_unit_test(test_rows_by_name)
# The work counters are part of the debug library.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_named_call_work)
    pineforge_add_unit_test(test_named_call_work)
endif()
