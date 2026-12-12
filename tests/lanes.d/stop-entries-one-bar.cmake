if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_stop_entries_one_bar)
    pineforge_add_unit_test(test_stop_entries_one_bar)
endif()
