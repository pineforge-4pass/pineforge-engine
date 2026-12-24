if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_time_close_outside_the_hours)
    pineforge_add_unit_test(test_time_close_outside_the_hours)
endif()
