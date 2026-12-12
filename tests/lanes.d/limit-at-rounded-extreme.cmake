if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_limit_at_rounded_extreme)
    pineforge_add_unit_test(test_limit_at_rounded_extreme)
endif()
