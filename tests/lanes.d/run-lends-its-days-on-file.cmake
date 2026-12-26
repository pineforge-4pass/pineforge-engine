if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_run_lends_its_days_on_file)
    pineforge_add_unit_test(test_run_lends_its_days_on_file)
endif()
