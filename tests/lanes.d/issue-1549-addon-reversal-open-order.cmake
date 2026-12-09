# An add-on entry, closes and a reversal on one bar: the closes fill first at the next open, then the long-side entry, then the short-side entry.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1549_addon_reversal_open_order)
    pineforge_add_unit_test(test_issue_1549_addon_reversal_open_order)
endif()
