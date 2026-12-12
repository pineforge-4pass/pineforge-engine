if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_submit_funds_boundaries)
    pineforge_add_unit_test(test_submit_funds_boundaries)
endif()
