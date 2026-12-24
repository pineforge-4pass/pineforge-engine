if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_of_a_day_behind_a_weekend)
    pineforge_add_unit_test(test_close_of_a_day_behind_a_weekend)
endif()
