# A stop live into the night leg of a split session fills on the night-leg open bar.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1391_night_leg_stop)
    pineforge_add_unit_test(test_issue_1391_night_leg_stop)
endif()
