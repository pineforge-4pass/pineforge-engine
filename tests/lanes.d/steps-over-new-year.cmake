if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_steps_over_new_year)
    pineforge_add_unit_test(test_steps_over_new_year)
endif()
