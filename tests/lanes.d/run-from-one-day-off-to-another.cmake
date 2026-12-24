if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_run_from_one_day_off_to_another)
    pineforge_add_unit_test(test_run_from_one_day_off_to_another)
endif()
