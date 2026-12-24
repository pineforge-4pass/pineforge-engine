if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_two_days_over_a_night_alone)
    pineforge_add_unit_test(test_two_days_over_a_night_alone)
endif()
