if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_early_day_behind_one_that_began_early)
    pineforge_add_unit_test(test_early_day_behind_one_that_began_early)
endif()
