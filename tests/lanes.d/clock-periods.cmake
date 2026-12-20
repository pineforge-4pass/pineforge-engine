if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_time_offset_elapsed_slots)
    pineforge_add_unit_test(test_time_offset_elapsed_slots)
endif()
