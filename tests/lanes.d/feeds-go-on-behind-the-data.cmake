if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_feeds_go_on_behind_the_data)
    pineforge_add_unit_test(test_feeds_go_on_behind_the_data)
endif()
