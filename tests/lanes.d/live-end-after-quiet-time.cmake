if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_end_after_quiet_time)
    pineforge_add_unit_test(test_live_end_after_quiet_time)
endif()
