if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_on_file_opens_on_a_later_date)
    pineforge_add_unit_test(test_week_on_file_opens_on_a_later_date)
endif()
