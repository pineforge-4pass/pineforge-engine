if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_then_reverse_percent_equity)
    pineforge_add_unit_test(test_close_then_reverse_percent_equity)
endif()
