if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_keeps_units_at_limit)
    pineforge_add_unit_test(test_exit_keeps_units_at_limit)
endif()
