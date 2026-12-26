if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_opening_is_not_visited_again)
    pineforge_add_unit_test(test_live_opening_is_not_visited_again)
endif()
