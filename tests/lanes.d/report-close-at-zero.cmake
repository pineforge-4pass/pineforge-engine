if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_report_close_at_zero)
    pineforge_add_unit_test(test_report_close_at_zero)
endif()
