if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_submitted_units_paths)
    pineforge_add_unit_test(test_submitted_units_paths)
endif()
