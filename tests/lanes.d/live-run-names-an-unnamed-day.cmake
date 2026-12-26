if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_run_names_an_unnamed_day)
    pineforge_add_unit_test(test_live_run_names_an_unnamed_day)
endif()
