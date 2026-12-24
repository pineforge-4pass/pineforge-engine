if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_on_file_waits_for_the_next_month)
    pineforge_add_unit_test(test_week_on_file_waits_for_the_next_month)
endif()
