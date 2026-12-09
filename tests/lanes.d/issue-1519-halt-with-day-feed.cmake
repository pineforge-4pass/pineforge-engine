# A sub-day request of the chart's own symbol with a daily feed completes the bucket a mid-day halt cuts short on the halt's last chart bar.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1519_halt_with_day_feed)
    pineforge_add_unit_test(test_issue_1519_halt_with_day_feed)
endif()
