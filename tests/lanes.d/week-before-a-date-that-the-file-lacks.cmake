if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_before_a_date_that_the_file_lacks)
    pineforge_add_unit_test(test_week_before_a_date_that_the_file_lacks)
endif()
