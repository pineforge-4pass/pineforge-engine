if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_stop_before_limit_exit)
    pineforge_add_unit_test(test_stop_before_limit_exit)
endif()
