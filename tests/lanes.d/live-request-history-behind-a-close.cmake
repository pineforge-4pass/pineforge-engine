if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_request_history_behind_a_close)
    pineforge_add_unit_test(test_live_request_history_behind_a_close)
endif()
