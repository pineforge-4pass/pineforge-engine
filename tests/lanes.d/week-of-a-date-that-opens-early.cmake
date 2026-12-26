# A date that opens days ahead, behind days off, begins its week and its month there, on charts that the run makes.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_of_a_date_that_opens_early)
    pineforge_add_unit_test(test_week_of_a_date_that_opens_early)
endif()
