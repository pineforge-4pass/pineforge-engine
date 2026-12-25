if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_next_week_on_file_ahead_of_a_night)
    pineforge_add_unit_test(test_next_week_on_file_ahead_of_a_night)
endif()
