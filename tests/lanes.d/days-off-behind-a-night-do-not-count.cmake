if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_off_behind_a_night_do_not_count)
    pineforge_add_unit_test(test_days_off_behind_a_night_do_not_count)
endif()
