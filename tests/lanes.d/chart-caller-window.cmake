if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_chart_caller_window)
    pineforge_add_unit_test(test_chart_caller_window)
endif()
