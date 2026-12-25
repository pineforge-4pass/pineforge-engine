if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_begins_ahead_of_the_list)
    pineforge_add_unit_test(test_month_begins_ahead_of_the_list)
endif()
