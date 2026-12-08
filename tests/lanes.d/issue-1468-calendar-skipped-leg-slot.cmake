# Last-bar flags before a skipped leg slot in a symbol calendar day (#1468).
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1468_calendar_skipped_leg_slot)
    pineforge_add_unit_test(test_issue_1468_calendar_skipped_leg_slot)
endif()
