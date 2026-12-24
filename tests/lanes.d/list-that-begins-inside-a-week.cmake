if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_list_that_begins_inside_a_week)
    pineforge_add_unit_test(test_list_that_begins_inside_a_week)
endif()
