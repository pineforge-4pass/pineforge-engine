if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1423_feed_hole_exit)
    pineforge_add_unit_test(test_issue_1423_feed_hole_exit)
endif()
