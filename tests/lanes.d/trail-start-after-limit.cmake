if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_trail_start_after_limit)
    pineforge_add_unit_test(test_trail_start_after_limit)
endif()
