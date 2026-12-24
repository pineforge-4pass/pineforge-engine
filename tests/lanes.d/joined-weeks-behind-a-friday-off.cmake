if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_weeks_behind_a_friday_off)
    pineforge_add_unit_test(test_joined_weeks_behind_a_friday_off)
endif()
