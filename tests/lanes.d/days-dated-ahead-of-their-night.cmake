if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_dated_ahead_of_their_night)
    pineforge_add_unit_test(test_days_dated_ahead_of_their_night)
endif()
