if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_price_step_of_two_counts)
    pineforge_add_unit_test(test_price_step_of_two_counts)
endif()
