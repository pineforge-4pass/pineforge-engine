list(APPEND TEST_SOURCES test_runtime_children)
pineforge_add_unit_test(test_runtime_children)

# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_runtime_children_work)
    pineforge_add_unit_test(test_runtime_children_work)
endif()
