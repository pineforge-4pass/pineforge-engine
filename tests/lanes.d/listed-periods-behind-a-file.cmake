if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_periods_behind_a_file)
    pineforge_add_unit_test(test_listed_periods_behind_a_file)
endif()
