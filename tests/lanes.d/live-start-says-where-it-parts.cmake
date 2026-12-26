if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_start_says_where_it_parts)
    pineforge_add_unit_test(test_live_start_says_where_it_parts)
endif()
