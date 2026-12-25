if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_script_large_sizes_close_whole)
    pineforge_add_unit_test(test_script_large_sizes_close_whole)
endif()
