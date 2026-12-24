if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_two_closes_in_one_calculation)
    pineforge_add_unit_test(test_two_closes_in_one_calculation)
endif()
