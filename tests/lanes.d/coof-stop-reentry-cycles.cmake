if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_coof_stop_reentry_cycles)
    pineforge_add_unit_test(test_coof_stop_reentry_cycles)
endif()
