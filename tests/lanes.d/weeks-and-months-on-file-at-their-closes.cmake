if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_and_months_on_file_at_their_closes)
    pineforge_add_unit_test(test_weeks_and_months_on_file_at_their_closes)
endif()
