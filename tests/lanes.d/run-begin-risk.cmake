if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_run_begin_risk)
    pineforge_add_unit_test(test_run_begin_risk)
endif()
