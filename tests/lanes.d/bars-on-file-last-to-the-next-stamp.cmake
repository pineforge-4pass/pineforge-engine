if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bars_on_file_last_to_the_next_stamp)
    pineforge_add_unit_test(test_bars_on_file_last_to_the_next_stamp)
endif()
