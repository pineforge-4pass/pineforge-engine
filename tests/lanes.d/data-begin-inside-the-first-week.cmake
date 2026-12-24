if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_data_begin_inside_the_first_week)
    pineforge_add_unit_test(test_data_begin_inside_the_first_week)
endif()
