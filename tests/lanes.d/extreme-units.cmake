if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_extreme_units)
    pineforge_add_unit_test(test_extreme_units)
endif()
