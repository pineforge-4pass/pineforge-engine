if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_stamps_ahead_of_their_day)
    pineforge_add_unit_test(test_official_stamps_ahead_of_their_day)
endif()
