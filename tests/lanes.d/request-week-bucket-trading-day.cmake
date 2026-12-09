# request.security "W" from a daily feed in a week with a non-trading weekday, dated by an
# installed symbol calendar (#1533).
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_week_bucket_trading_day)
    pineforge_add_unit_test(test_request_week_bucket_trading_day)
endif()
