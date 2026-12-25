if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_yesterdays_close_waits_for_yesterday)
    pineforge_add_unit_test(test_yesterdays_close_waits_for_yesterday)
endif()
