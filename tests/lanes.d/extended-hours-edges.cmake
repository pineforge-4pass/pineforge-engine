if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_extended_hours_edges)
    pineforge_add_unit_test(test_extended_hours_edges)
endif()
