if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_part_of_a_day_in_minutes)
    pineforge_add_unit_test(test_part_of_a_day_in_minutes)
endif()
