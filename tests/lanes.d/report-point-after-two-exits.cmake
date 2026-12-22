if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_report_point_after_two_exits)
    pineforge_add_unit_test(test_report_point_after_two_exits)
endif()
