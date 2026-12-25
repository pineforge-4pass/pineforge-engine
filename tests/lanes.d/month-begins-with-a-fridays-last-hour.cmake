if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_begins_with_a_fridays_last_hour)
    pineforge_add_unit_test(test_month_begins_with_a_fridays_last_hour)
endif()
