if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_change_where_time_opens)
    pineforge_add_unit_test(test_change_where_time_opens)
endif()
