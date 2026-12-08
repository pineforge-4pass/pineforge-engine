# request.security "W" ending on the symbol calendar's last trading day of the week.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_security_week_calendar_last_day)
    pineforge_add_unit_test(test_security_week_calendar_last_day)
endif()
