if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_fx_first_rate_sizes)
    pineforge_add_unit_test(test_fx_first_rate_sizes)
endif()
