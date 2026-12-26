if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_files_dated_by_their_openings)
    pineforge_add_unit_test(test_files_dated_by_their_openings)
endif()
