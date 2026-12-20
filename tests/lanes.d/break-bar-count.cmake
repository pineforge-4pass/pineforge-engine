if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_break_bar_count)
    pineforge_add_unit_test(test_break_bar_count)
endif()
