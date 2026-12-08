# request.security "W" on a two-leg session ending on the symbol calendar's last trading day (#1454).
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1454_two_leg_week_end)
    pineforge_add_unit_test(test_issue_1454_two_leg_week_end)
endif()
