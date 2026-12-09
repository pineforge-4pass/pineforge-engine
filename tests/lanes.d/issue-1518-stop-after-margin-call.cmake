# A margin call and a refused opposite entry at one open keep the short's stop.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1518_stop_after_margin_call)
    pineforge_add_unit_test(test_issue_1518_stop_after_margin_call)
endif()
