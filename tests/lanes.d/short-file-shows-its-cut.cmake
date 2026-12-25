if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_short_file_shows_its_cut)
    pineforge_add_unit_test(test_short_file_shows_its_cut)
endif()
