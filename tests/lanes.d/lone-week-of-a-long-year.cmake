if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_lone_week_of_a_long_year)
    pineforge_add_unit_test(test_lone_week_of_a_long_year)
endif()
