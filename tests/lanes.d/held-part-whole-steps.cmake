if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_held_part_whole_steps)
    pineforge_add_unit_test(test_held_part_whole_steps)
endif()
