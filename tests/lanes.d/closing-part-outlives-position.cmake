if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_closing_part_outlives_position)
    pineforge_add_unit_test(test_closing_part_outlives_position)
endif()
