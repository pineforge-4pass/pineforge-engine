if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_takes_its_own_units)
    pineforge_add_unit_test(test_close_takes_its_own_units)
endif()
