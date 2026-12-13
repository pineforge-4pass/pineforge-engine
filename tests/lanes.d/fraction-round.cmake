if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_fraction_round)
    pineforge_add_unit_test(test_fraction_round)
endif()
