if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_percent_size_fixed_at_call)
    pineforge_add_unit_test(test_percent_size_fixed_at_call)
endif()
