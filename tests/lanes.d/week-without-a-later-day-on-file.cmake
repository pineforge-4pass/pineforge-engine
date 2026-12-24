if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_without_a_later_day_on_file)
    pineforge_add_unit_test(test_week_without_a_later_day_on_file)
endif()
