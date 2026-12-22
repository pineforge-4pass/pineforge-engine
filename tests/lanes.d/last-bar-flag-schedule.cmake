if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_bar_flag_schedule)
    pineforge_add_unit_test(test_last_bar_flag_schedule)
endif()
