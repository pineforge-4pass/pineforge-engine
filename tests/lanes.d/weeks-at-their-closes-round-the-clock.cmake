if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_at_their_closes_round_the_clock)
    pineforge_add_unit_test(test_weeks_at_their_closes_round_the_clock)
endif()
