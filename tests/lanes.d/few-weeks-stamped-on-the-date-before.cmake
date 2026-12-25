if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_few_weeks_stamped_on_the_date_before)
    pineforge_add_unit_test(test_few_weeks_stamped_on_the_date_before)
endif()
