if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_fractional_rest)
    pineforge_add_unit_test(test_close_fractional_rest)
endif()
