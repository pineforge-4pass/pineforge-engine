if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_240_daily_feed_last_slot)
    pineforge_add_unit_test(test_request_240_daily_feed_last_slot)
endif()
