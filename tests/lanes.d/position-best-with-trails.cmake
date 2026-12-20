if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_position_best_with_trails)
    pineforge_add_unit_test(test_position_best_with_trails)
endif()
