if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_weeks_on_file_at_the_same_closes)
    pineforge_add_unit_test(test_own_weeks_on_file_at_the_same_closes)
endif()
