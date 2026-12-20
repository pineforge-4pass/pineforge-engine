if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_trail_first_observation)
    pineforge_add_unit_test(test_trail_first_observation)
endif()
