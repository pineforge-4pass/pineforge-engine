if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_cut_between_two_sessions)
    pineforge_add_unit_test(test_weeks_cut_between_two_sessions)
endif()
