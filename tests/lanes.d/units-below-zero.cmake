if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_units_below_zero)
    pineforge_add_unit_test(test_units_below_zero)
endif()
